#include "diagnostics/run.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <print>
#include <sstream>

#include "cpu/arena.h"
#include "common/fast_hash.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/perf_capture.h"
#include "diagnostics/perf_recorder.h"
#include "diagnostics/vu1_compare.h"
#include "diagnostics/vu1_machine.h"
#include "recompiler/census.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/recompile.h"
#include "recompiler/vu.h"
#include "render/vu1_programs.h"
#include "install/disc.h"
#include "mods/mods.h"
#include "setup/compiler.h"
#include "setup/module.h"
#include "system/program.h"
#include "system/guest_memory.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

namespace {

// ---- run --selftest fault ----
// Small stand-ins for generated code: each does one thing a translated function can do. The hardware and
// unmapped addresses are the ones the arena leaves inaccessible (DESIGN.txt section 2).

void probe_ram(Context& c) { c.gpr[2].lo = lw(0x1000, 0x0020'0000); }
void probe_hardware_load(Context& c) { c.gpr[2].lo = lw(0x1000'F000u, 0x0020'0010); }
void probe_gs_store(Context&) { sw(0x1200'1000u, 7, 0x0020'0020); }
void probe_unmapped_load(Context& c) { c.gpr[2].lo = lbu(0x0400'0000u); }
void probe_discarded_load(Context&) { (void)lq(0x0400'0008); }
void probe_partial_store(Context&) { swr(0x0400'0001, 42); }
void probe_misaligned(Context& c) { c.gpr[2].lo = lw(0x1002, 0x0020'0040); }

std::optional<GuestStop> run_probe(GuestFn probe) {
    Context c;
    context_reset(c);
    try {
        run_guest(c, probe);
    } catch (const GuestStop& s) {
        return s;
    }
    return std::nullopt;
}

int fault_selftest(JsonWriter& out) {
    bool all = true;
    out.begin_object().key("checks").begin_array();
    const auto check = [&](std::string_view name, bool ok, const std::string& detail = {}) {
        out.begin_object().field("check", name).field("ok", ok);
        if (!detail.empty()) out.field("detail", detail);
        out.end_object();
        if (!ok) std::println(stderr, "FAILED {} {}", name, detail);
        all &= ok;
    };
    std::optional<Arena> arena;
    try {
        arena.emplace();
    } catch (const Failure& e) {
        check("the guest window can be reserved", false, e.what());
        out.end_array().field("ok", false).end_object();
        return 1;
    }

    check("an access to mapped memory is untouched", !run_probe(probe_ram));

    const FunctionEntry probe_table[] = {{0x0020'0000, probe_hardware_load, 0x0020'0020}};
    size_t prior_count = 0;
    const auto* prior = function_table(prior_count);
    set_function_table(probe_table, 1);
    const auto hardware = run_probe(probe_hardware_load);
    set_function_table(prior, prior_count);
    const auto intc = ps2::hardware_register(0x1000'F000);
    check("a load from a hardware register page is a HardwareReached stop naming the register",
          hardware && intc && hardware->reason == StopReason::HardwareReached && hardware->arg0 == 0x1000'F000 &&
              !hardware->arg1 && !hardware->pc &&
              (!hardware->function || hardware->function == 0x0020'0000) &&
              stop_report_json(*hardware).contains("\"size\": null") &&
              std::string_view(hardware->text) == (intc->name.empty() ? intc->unit : intc->name),
          hardware ? std::string(stop_report_json(*hardware)) : "no stop");

    const auto gs = run_probe(probe_gs_store);
    check("a store to a GS register is a HardwareReached stop with the store flag",
          gs && gs->reason == StopReason::HardwareReached && gs->arg0 == 0x1200'1000 && (gs->arg1 & 0x100) &&
              std::string_view(gs->text) == "CSR");

    const auto unmapped = run_probe(probe_unmapped_load);
    check("a load from an address nothing maps is a MemoryFault stop",
          unmapped && unmapped->reason == StopReason::MemoryFault && unmapped->arg0 == 0x0400'0000 &&
              !(unmapped->arg1 & 0x100));

    const auto discarded = run_probe(probe_discarded_load);
    check("a discarded quadword load still faults", discarded && discarded->reason == StopReason::MemoryFault);
    const auto partial = run_probe(probe_partial_store);
    check("a partial store faults as a write at the first addressed byte",
          partial && partial->reason == StopReason::MemoryFault && partial->arg0 == 0x0400'0001 && (partial->arg1 & 0x100));

    const auto misaligned = run_probe(probe_misaligned);
    check("a stop thrown by guest code passes through unchanged",
          misaligned && misaligned->reason == StopReason::AddressError && misaligned->pc == 0x0020'0040);

    Context context{};
    const auto error = run_guest_catching(context, [](Context&) { throw std::runtime_error("native failure"); });
    check("a native exception retains its message and internal-error classification",
          error && error->reason == StopReason::HostError && std::string_view(error->text) == "native failure");
    check("the window works after the faults", !run_probe(probe_ram));
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

#if P3FES_HAVE_GUEST

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

struct FrameAudit {
    struct Counter {
        u64 tick = 0, hits = 0;
        u32 last = 0;
        double step = 0;
        bool floating = false;
    };
    struct Task {
        struct Motion {
            u64 tick;
            float phase, x, y, z, right, forward;
            std::optional<double> yaw;
            u64 pose = 0, attachments = 0;
        };
        std::vector<Motion> motion;
        struct Sample {
            u64 calls = 0, draws = 0, hash = 0;
            std::optional<Motion> point;
        } sample, pending;
        std::string name;
        u32 priority = 0, target = 0;
        u64 calls = 0, frames = 0, last = 0, draws = 0;
        u64 extra_calls = 0, extra_draws = 0, state_hash = 0, draw_hash = 0;
        u64 displayed = 0, changed = 0, last_display = 0;
        u64 previous = 0, first_extra = 0, missing = 0, stalled = 0, moving = 0;
        bool changed_between = false;
        std::unordered_map<u64, Counter> counters;
        std::map<std::pair<u32, u32>, u64> callbacks;
    };
    std::map<std::pair<std::string, u32>, Task> tasks;
    u64 first = 1, draw_start = 0;
    size_t bone_start = 0, mesh_start = 0, command_start = 0;
    bool in_extra = false, sampled = false;
    bool trace_motion = false;
    u32 player = 0;
    u32 between = 0;
    u64 tick = 0, full = 0, displayed = 0, changed = 0, changed_extra = 0;
    u64 bone_changes = 0, mesh_changes = 0, sprite_changes = 0;
    double last_sample = 0, min_step_ms = 0, max_step_ms = 0;
    u64 bones = 0, meshes = 0, sprites = 0, full_hash = 0;
    std::string audio_hash;
    bool hashing_audio = false;
    Task* current = nullptr;
    Task* pending_task = nullptr;
    u32 pending_player = 0;
    // A first sighting copies a mesh into the vertex pool. Subsequent draws refer to its cache
    // entry, which an extra frame may already have populated. Hash the actual vertices in draw
    // order so cache residency can neither create false differences nor hide moving geometry.
    static u64 vertices(const graphics::DrawList& list, size_t start, bool sprites_only, u64 hash = 0) {
        using namespace graphics;
        for (size_t i = start; i < list.commands.size(); ++i) {
            const auto& cmd = list.commands[i];
            if (cmd.op == Cmd::Draw) {
                hash = hash_wide(list.vertices.data() + cmd.a, sizeof(Vertex) * cmd.count, hash);
            } else if (!sprites_only && (cmd.op == Cmd::DrawMesh || cmd.op == Cmd::DrawFill)) {
                hash = hash_wide(list.vertices.data() + cmd.a, sizeof(Vertex) * cmd.d, hash);
            } else if (!sprites_only && cmd.op == Cmd::DrawCached) {
                const auto& mesh = *list.cached[cmd.a];
                if (!(cmd.c & 1)) {
                    hash = hash_wide(mesh.vertices.data(), sizeof(Vertex) * mesh.vertices.size(), hash);
                } else {
                    auto dual = mesh.vertices;
                    for (size_t j = 0; j < dual.size(); ++j) dual[j].u = mesh.uv2[2*j], dual[j].v = mesh.uv2[2*j+1];
                    hash = hash_wide(dual.data(), sizeof(Vertex) * dual.size(), hash);
                }
            }
        }
        return hash;
    }
    // What the draws and clears of a complete tick use besides their vertices and transforms: the GS state (without the
    // handles, which count what each run created), normals, skin weights, lights and brushes. Uploads are left out: an
    // extra frame may already have made them.
    static u64 state_digest(const graphics::DrawList& list) {
        using namespace graphics;
        u64 hash = 0;
        const auto mix = [&](auto... v) { ((hash = (hash ^ static_cast<u64>(v)) * 1099511628211ull), ...); };
        const auto append = [&](const auto& v, size_t first, size_t count) {
            if (first < v.size()) hash = hash_wide(v.data() + first, std::min(count, v.size() - first) * sizeof(v.front()), hash);
        };
        const GsState* state = nullptr;
        for (const auto& cmd : list.commands) {
            if (cmd.op == Cmd::SetState) state = &list.states[cmd.handle];
            if (cmd.op == Cmd::Clear) mix(cmd.a, cmd.b, cmd.c, cmd.address, cmd.reserved);
            const bool cached = cmd.op == Cmd::DrawCached, mesh = cmd.op == Cmd::DrawMesh || cached;
            if (cmd.op != Cmd::Draw && cmd.op != Cmd::DrawFill && !mesh) continue;
            if (state) {
                const GsState& s = *state;
                mix(s.frame_mask, s.depth_mask, s.blend, s.blend_a, s.blend_b, s.blend_c, s.blend_d, s.blend_fix);
                mix(s.alpha_test, s.alpha_method, s.alpha_ref, s.alpha_fail, s.dest_alpha_test, s.dest_alpha_method);
                mix(s.depth_test, s.depth_method, s.fog, s.fog_colour[0], s.fog_colour[1], s.fog_colour[2]);
                mix(s.texture != 0, s.palette != 0, s.texture_is_target, s.target_texture_size[0], s.target_texture_size[1]);
                mix(s.target_texture_psm.value_or(UINT32_MAX), s.target_texture_pitch, s.textured, s.function, s.tcc, s.wrap_s, s.wrap_t);
                mix(s.region[0], s.region[1], s.region[2], s.region[3], s.bilinear, s.mip_levels, s.mip_filter);
                mix(std::bit_cast<u32>(s.lod_bias), std::bit_cast<u32>(s.lod_scale), s.ta0, s.ta1, s.aem, s.clut_offset);
                mix(s.gouraud, s.mesh_cull, s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3], s.offset[0], s.offset[1]);
                mix(s.colour_clamp, s.exact_depth.has_value(), s.exact_depth.value_or(0), s.dimx, s.dither);
                mix(s.alpha_blend_per_pixel, s.fba, s.scene_sample);
            }
            if (cmd.op == Cmd::DrawFill) append(list.fills, cmd.handle, 1);
            if (cached) {
                const auto& source = *list.cached[cmd.a];
                append(source.normals, 0, source.normals.size());
                if (cmd.handle) append(source.skin, 0, source.skin.size());
            } else if (mesh) {
                if (cmd.c != DrawList::kNoNormals) append(list.normals, size_t{cmd.c} * 3, size_t{cmd.d} * 3);
                if (cmd.address && cmd.handle) append(list.skin, cmd.address - 1, cmd.d);
            }
        }
        append(list.local_lights, 0, list.local_lights.size());
        return hash;
    }
    void finish_task(const graphics::DrawList& list) {
        if (current && player && current->target == 0x001e13f0) {
            // Unlike a mesh in camera space the player's root isolates steering from the
            // camera follow, animation and visibility changes.
            const auto read = [&](u32 offset) { return system::guest_read<float>(player + offset); };
            current->sample.point = Task::Motion{tick, in_extra ? cpu::g_frame_fraction : 1.f,
                                          read(0x30), read(0x34), read(0x38), read(0), read(8), {}};
        }
        if (current && list.draws > draw_start) {
            auto& sample = current->sample;
            if (trace_motion && !sample.point && mesh_start < list.meshes.size()) {
                const auto& m = list.meshes[mesh_start].model_view;
                sample.point = Task::Motion{tick, in_extra ? cpu::g_frame_fraction : 1.f,
                                              m[12], m[13], m[14], m[0], m[2], {}};
                // Monitor child transforms separately. A moving body or camera can mask a
                // held attachment in the hash of the character pass as a whole.
                if (current->target == 0x0019e330 && player && system::guest_ram_range(player, 0x3f0)) {
                    for (u32 slot = player + 0x3b4; slot < player + 0x3f0; slot += 12) {
                        const u32 model = system::rd32(slot + 4);
                        if (!(system::guest_read<u8>(slot) & 1) || !model || !system::guest_ram_range(model, 0x40)) continue;
                        auto& hash = sample.point->attachments;
                        hash = hash_wide(system::guest_ptr(model), 0x40, hash);
                    }
                }
                for (size_t i = command_start; i < list.commands.size(); ++i) {
                    const auto& cmd = list.commands[i];
                    if ((cmd.op == graphics::Cmd::DrawMesh || cmd.op == graphics::Cmd::DrawCached) && cmd.handle) {
                        sample.point->pose = hash_wide(list.bones.data() + 12 * cmd.reserved,
                                                         sizeof(float) * 12 * cmd.handle);
                        break;
                    }
                }
                // The first mesh can change as objects enter the view. Track the actual view
                // direction too, from the same RenderWare matrix that camera_transform reads.
                const u32 camera = system::graphics_state().camera.address;
                if (camera && system::guest_ram_range(camera, 0x60)) {
                    const float x = system::guest_read<float>(camera + 0x20);
                    const float z = system::guest_read<float>(camera + 0x40);
                    if (std::isfinite(x) && std::isfinite(z) && (x || z))
                        sample.point->yaw = std::atan2(static_cast<double>(z), x);
                }
            }
            auto append = [&](const auto& v, size_t start) {
                if (start < v.size())
                    sample.hash = hash_wide(v.data() + start, (v.size() - start) * sizeof(v.front()), sample.hash);
            };
            append(list.bones, bone_start);
            append(list.meshes, mesh_start);
            sample.hash = vertices(list, command_start, false, sample.hash);
            sample.draws += list.draws - draw_start;
        }
        current = nullptr;
        draw_start = list.draws;
        bone_start = list.bones.size();
        mesh_start = list.meshes.size();
        command_start = list.commands.size();
    }
    void reset_sample() {
        for (auto& [id, t] : tasks) t.sample = pending_task ? t.pending : Task::Sample{};
        current = pending_task;
        player = pending_player;
        pending_task = nullptr;
        pending_player = 0;
        in_extra = false;
    }
    void finish_sample(bool visible) {
        // Track layers present on consecutive ticks. A static HUD needs no rate adjustment.
        for (auto& [id, t] : tasks) {
            if (visible && t.sample.point) t.motion.push_back(*t.sample.point);
            const u64 h = t.sample.draws ? t.sample.hash : 0;
            if (visible) {
                if (h) ++t.displayed;
                if (h && t.last_display && h != t.last_display) ++t.changed;
                t.last_display = h;
            }
            if (in_extra) {
                t.extra_calls += t.sample.calls;
                t.extra_draws += t.sample.draws;
                if (!between) t.first_extra = h;
                else if (h != t.first_extra) t.changed_between = true;
            } else {
                t.draws += t.sample.draws;
                if (h) t.draw_hash = hash_wide(&h, sizeof(h), t.draw_hash);
                if (t.previous && h) {
                    if (h != t.previous) ++t.moving;
                    if (between && !t.changed_between) {
                        if (!t.first_extra) ++t.missing;
                        else if (h != t.previous && (t.first_extra == h || t.first_extra == t.previous)) ++t.stalled;
                    }
                }
                t.previous = h;
                t.changed_between = false;
            }
        }
        between = in_extra ? between + 1 : 0;
        reset_sample();
    }
    void call(u32 target, u32 pc) {
        using namespace system;
        auto& g = graphics_state();
        if (g.presents + 1 < first) return;
        // An external action can cancel a partial pass before it reaches present.
        if (in_extra && !cpu::g_frame_fraction) reset_sample();
        if (pc == 0x0019405c) {
            if (!hashing_audio && !perf::recorder()) {
                auto& s = services();
                s.audio->mixer.set_hash_window(audio::Mixer::samples_at(s.kernel.now()), UINT64_MAX);
                hashing_audio = true;
            }
            // A second scheduler pass can start before a flip. Those sprites belong
            // to the committed list as well as every additional sample of that list.
            const bool suspend = !in_extra && cpu::g_frame_fraction && current;
            if (suspend) {
                pending_task = current;
                pending_player = player;
            }
            finish_task(g.list);
            if (suspend)
                for (auto& [id, t] : tasks) t.pending = t.sample;
            in_extra = cpu::g_frame_fraction != 0;
            const u32 task = rd32(0x007d2cf0 - 0x4c68);
            if (!guest_ram_range(task, 0x68)) return;
            std::string name = guest_string(task, 24);
            for (auto& c : name) if (c < 32 || c > 126) c = '?';
            auto& t = tasks[{name, target}];
            current = &t;
            t.name = name;
            t.priority = rd32(task + 0x20);
            t.target = target;
            tick = g.presents + 1;
            if (trace_motion && target == 0x001e13f0) {
                // rotate pc -> rotation data -> collision task -> controller -> model
                u32 address = task;
                for (u32 offset : {0x3cu, 0x44u, 0x3cu, 0x10u}) {
                    if (!address || !guest_ram_range(address, offset + 4)) { address = 0; break; }
                    address = rd32(address + offset);
                }
                if (address && guest_ram_range(address, 0x40)) player = address;
            }
            if (in_extra) ++t.sample.calls;
            else {
                ++t.calls;
                if (t.last != tick) ++t.frames;
                t.last = tick;
            }
        } else if (current && !cpu::g_frame_fraction && target < 0x00490000) {
            ++current->callbacks[{pc, target}];
        }
    }
    // A recurring update must read back the preceding tick's value at the same destination.
    // Ignore scratch, the guest stack and library internals. Never walk a guest memory range.
    void store(u32 address, u32 bytes, u32 pc, u32 value) {
        if (!current || in_extra || !pc || pc >= 0x00460000 || address < 0x00600000 || address >= 0x01ff0000 ||
            pc == 0x001940e0 || pc == 0x001940e4) return;
        // A wider store comes without its value: its size stands for it, so its place and order still count.
        current->state_hash = ((current->state_hash ^ (u64{pc} << 32 | (bytes > 4 ? bytes : value))) * 1099511628211ull) ^ address;
        if (bytes > 4) return;
        u32 old = 0;
        std::memcpy(&old, system::guest_ptr(address), bytes);
        if (value == old) return;
        const u32 mask = UINT32_MAX >> ((4 - bytes) * 8);
        const u32 delta = (value - old) & mask;
        const bool integer = delta == 1 || delta == mask;
        double step = delta == 1 ? 1.0 : -1.0;
        if (!integer) {
            if (bytes != 4) return;
            const float a = std::bit_cast<float>(old), b = std::bit_cast<float>(value);
            step = static_cast<double>(b) - a;
            if (!(std::abs(step) >= 1e-7 && std::abs(step) <= 10000 && std::abs(a) < 1e6)) return;
        }
        auto& counter = current->counters[u64{pc} << 32 | address];
        if (counter.tick + 1 == tick && counter.last == old && counter.floating == !integer) ++counter.hits;
        counter.last = value;
        counter.tick = tick;
        counter.step = step;
        counter.floating = !integer;
    }
    void present(const graphics::DrawList& list) {
        finish_task(list);
        const bool measuring = tick && tick >= first;
        if (!measuring && (cpu::g_frame_fraction || system::graphics_state().presents + 1 != first)) return;
        const bool visible = cpu::g_frame_fraction || system::services().frame_rate.show_tick;
        const bool additional = between != 0;
        if (measuring) finish_sample(visible);
        auto digest = [](const auto& v) { return hash_wide(v.data(), v.size() * sizeof(v.front())); };
        const u64 b = digest(list.bones), m = digest(list.meshes), s = vertices(list, 0, true);
        if (measuring && visible) {
            // A high frame count alone cannot distinguish smooth motion from repeated short
            // steps and periodic jumps. Measure the game time represented by consecutive images.
            const double time = static_cast<double>(tick - 1) + (cpu::g_frame_fraction ? cpu::g_frame_fraction : 1.f);
            if (displayed) {
                const double step_ms = (time - last_sample) * 1001.0 / 30;
                if (displayed == 1 || step_ms < min_step_ms) min_step_ms = step_ms;
                if (step_ms > max_step_ms) max_step_ms = step_ms;
            }
            last_sample = time;
            ++displayed;
            if (sampled && (b != bones || m != meshes || s != sprites)) {
                ++changed;
                if (additional) ++changed_extra;
            }
            if (sampled && b != bones) ++bone_changes;
            if (sampled && m != meshes) ++mesh_changes;
            if (sampled && s != sprites) ++sprite_changes;
        }
        if (!cpu::g_frame_fraction && measuring) {
            ++full;
            const u64 values[] = {b, m, s, state_digest(list)};
            full_hash = hash_wide(values, sizeof(values), full_hash);
        }
        if (visible) {
            bones = b, meshes = m, sprites = s;
            sampled = true;
        }
    }
    std::vector<std::string> differences(const FrameAudit& original) const {
        std::vector<std::string> issues;
        if (!full || full != original.full) issues.emplace_back("tick count");
        if (full_hash != original.full_hash) issues.emplace_back("draws at original ticks");
        if (audio_hash.empty() || audio_hash != original.audio_hash) issues.emplace_back("mixed audio");
        for (const auto& [id, t] : original.tasks) {
            const auto it = tasks.find(id);
            if (it == tasks.end() || t.calls != it->second.calls || t.state_hash != it->second.state_hash ||
                t.draws != it->second.draws || t.callbacks != it->second.callbacks || t.draw_hash != it->second.draw_hash)
                issues.push_back(t.name + " " + hex32(t.target));
        }
        for (const auto& [id, t] : tasks)
            if (t.calls && !original.tasks.contains(id)) issues.push_back(t.name + " " + hex32(t.target));
        return issues;
    }
    void report(JsonWriter& out) {
        out.key("timing").begin_object().field("ticks", full).field("output_frames", displayed)
           .field("changed_frames", changed).field("extra_frames", displayed - std::min(full, displayed));
        out.field("min_game_step_ms", min_step_ms).field("max_game_step_ms", max_step_ms);
        out.field("changed_extra_frames", changed_extra).field("bone_changes", bone_changes).field("mesh_changes", mesh_changes)
           .field("sprite_changes", sprite_changes).field("tick_draw_hash", std::format("{:016x}", full_hash))
           .field("audio_sha256", audio_hash).end_object();
        std::vector<const Task*> gaps;
        for (const auto& [id, t] : tasks) if (t.missing || t.stalled) gaps.push_back(&t);
        std::ranges::stable_sort(gaps, [](auto a, auto b) {
            return std::tie(a->missing, a->stalled) > std::tie(b->missing, b->stalled);
        });
        out.key("motion_gaps").begin_array();
        for (const auto* t : gaps)
            out.begin_object().field("name", t->name).field("function", hex32(t->target))
               .field("missing_ticks", t->missing).field("held_ticks", t->stalled).end_object();
        out.end_array();
        out.key("frame_audit").begin_array();
        for (const auto& [key, t] : tasks) {
            out.begin_object().field("name", t.name).field("priority", t.priority).field("function", hex32(t.target));
            out.field("frames", t.frames).field("calls", t.calls).field("draws", t.draws);
            out.field("extra_calls", t.extra_calls).field("extra_draws", t.extra_draws);
            out.field("moving_ticks", t.moving);
            if (t.displayed) out.field("displayed_frames", t.displayed).field("changed_frames", t.changed);
            if (!t.motion.empty()) {
                out.key("motion").begin_array();
                for (const auto& p : t.motion) {
                    out.begin_object().field("tick", p.tick).field("phase", p.phase)
                        .field("x", p.x).field("y", p.y).field("z", p.z)
                        .field("right_x", p.right).field("right_z", p.forward);
                    if (p.yaw) out.field("camera_yaw_rad", *p.yaw);
                    if (p.pose) out.field("bone_hash", std::format("{:016x}", p.pose));
                    if (p.attachments) out.field("attachment_hash", std::format("{:016x}", p.attachments));
                    out.end_object();
                }
                out.end_array();
            }
            out.field("tick_write_hash", std::format("{:016x}", t.state_hash));
            std::map<u32, Counter> by_site;
            for (const auto& [id, counter] : t.counters) {
                if (counter.hits < 2) continue;
                auto& best = by_site[static_cast<u32>(id >> 32)];
                if (best.hits < counter.hits) best = counter;
            }
            out.key("recurring_updates").begin_array();
            for (const auto& [pc, counter] : by_site)
                out.begin_object().field("site", hex32(pc)).field("repeats", counter.hits)
                   .field("type", counter.floating ? "float" : "integer").field("last_step", counter.step).end_object();
            out.end_array();
            out.key("callbacks").begin_array();
            for (const auto& [pair, count] : t.callbacks)
                out.begin_object().field("site", hex32(pair.first)).field("target", hex32(pair.second)).field("calls", count).end_object();
            out.end_array().end_object();
        }
        out.end_array();
    }
};
thread_local FrameAudit* audit = nullptr;

// What the census knows about the guest function that holds `pc`.
void describe_function(JsonWriter& out, std::string_view key, const ee::Analysis& analysis,
                       const std::map<u32, NamedFunction>& named, u32 pc) {
    const ee::Function* f = analysis.function_containing(pc);
    if (!f) return;
    out.key(key).begin_object();
    out.field("start", hex32(f->start)).field("end", hex32(f->end));
    if (const auto it = named.find(f->start); it != named.end())
        out.field("name", it->second.name).field("library", it->second.library).field("evidence", it->second.evidence);
    out.end_object();
}

int run_guest_program(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const EeImage image = load_executable(paths);
    system::ProgramOptions program;
    program.real_seconds = 10;
    if (const auto it = options.find("seconds"); it != options.end()) program.real_seconds = std::stod(it->second);
    if (const auto it = options.find("virtual-seconds"); it != options.end())
        program.kernel.time_limit_cycles = static_cast<u64>(std::stod(it->second) * static_cast<double>(system::kEeHz));
    // DESIGN.txt section 2 stops at any timer mode that enables an overflow interrupt; the game's own timer 0 needs
    // one (K-TIMER-OVF), so it is allowed unless this is asked for.
    if (options.contains("stop-on-timer-overflow")) program.kernel.timer_overflow_interrupts = 0;

    program.services.iso = paths.iso.empty() ? find_iso(paths.root) : paths.iso;
    mods::Result loaded_mods;
    setup::Module module{guest::kFunctionTable, guest::kFunctionTableSize, guest::f_00100008};
    if (const auto it = options.find("mods"); it != options.end()) {
        loaded_mods = mods::load_packages(program.services.iso, utf8_path(it->second));
        if (loaded_mods.patches.code) {
            std::atomic<double> progress{0};
            module = setup::load_module(setup::build_mods(paths, loaded_mods.patches, false, progress));
        }
        program.services.packages = &loaded_mods;
    }
    program.services.knowledge = paths.knowledge;
    program.services.trace_calls = options.contains("trace-calls");
    if (const auto it = options.find("fps"); it != options.end()) {
        const double hz = decimal_number(it->second, "--fps");
        if (!(hz >= 30 && hz <= 1000)) usage_error("run --fps wants a rate from 30 to 1000 Hz");
        program.services.fps_millihz = static_cast<u32>(std::round(hz * 1000));
    }
    if (const auto it = options.find("fps-from"); it != options.end())
        program.services.fps_from = std::max<u64>(1, std::stoull(it->second));
    if (const auto it = options.find("frames"); it != options.end())
        program.services.frame_limit = std::stoull(it->second);
    if (const auto it = options.find("ticks"); it != options.end())
        program.services.tick_limit = std::stoull(it->second);
    program.services.card_directory = system::scratch_card_directory(paths.local);
    program.services.skip_opening = options.contains("skip-opening");
    // The scratch card starts with a copy of these saves (a folder holding save folders, such as a copy of
    // data/user/memcards/slot1): scripted runs can load a save instead of playing up to it.
    if (const auto it = options.find("card-seed"); it != options.end())
        program.services.card_seed = utf8_path(it->second);
    // The renderer draws every frame offscreen (DESIGN.txt section 10); --no-render turns it off for a fast boot check.
    program.services.render = !options.contains("no-render");
    program.services.render_warp = options.contains("warp");
    program.services.render_debug = options.contains("d3d-debug");
    // The internal resolution scale (an enhancement, knowledge/render_rules.md R-SCALE): 1 is the reference.
    if (const auto it = options.find("scale"); it != options.end()) {
        const u64 scale = whole_number(it->second, "--scale");
        if (scale < 1 || scale > 8) usage_error("run --scale wants a whole number from 1 to 8, not '{}'", it->second);
        program.services.render_scale = static_cast<u32>(scale);
    }
    // Widescreen 16:9 (an enhancement, knowledge/graphics_bindings.md G-WIDE and render_rules.md R-WIDE).
    program.services.render_widescreen = options.contains("widescreen");
    program.services.render_filters = parse_filters(options);
    program.services.stop_on_opaque = options.contains("stop-on-opaque");
    program.services.screenshot_dir = paths.local / "screenshots";
    if (const auto it = options.find("screenshots"); it != options.end()) {
        std::string list = it->second.empty() ? "last" : it->second;
        std::ranges::replace(list, ',', ' ');
        std::istringstream tokens(list);
        std::string token;
        while (tokens >> token) {
            if (token == "last") {
                program.services.screenshot_last = true;
                continue;
            }
            program.services.screenshot_frames.push_back(whole_number(token, "--screenshots (or last)"));
        }
    }
    if (const auto it = options.find("screenshot-every"); it != options.end())
        program.services.screenshot_every = std::stoull(it->second);
    if (!program.services.screenshot_frames.empty() || program.services.screenshot_every ||
        program.services.screenshot_last)
        fs::create_directories(program.services.screenshot_dir);
    if (const auto it = options.find("input"); it != options.end()) {
        const auto bytes = read_file(utf8_path(it->second));
        program.services.input_script.assign(bytes.begin(), bytes.end());
    }
    // What the mixer produced (16-bit PCM WAV): headless runs are muted for the user.
    if (const auto it = options.find("audio-capture"); it != options.end())
        program.services.audio_capture = utf8_path(it->second);
    // A performance capture of a window of presents (DESIGN.txt section 8): zones, per-present times, the sampling
    // profiler and the fingerprint; the run ends at the window's last present unless --frames asks for earlier.
    std::unique_ptr<perf::Recorder> recorder;
    if (const auto it = options.find("perf-capture"); it != options.end()) {
        perf::RecorderOptions ro;
        const std::string& spec = it->second;
        const size_t colon = spec.find(':');
        ro.first = whole_number(spec.substr(0, colon), "--perf-capture <first present>[:<count>]");
        if (colon != std::string::npos) ro.count = whole_number(spec.substr(colon + 1), "--perf-capture <first>:<count>");
        if (const auto n = options.find("perf-name"); n != options.end()) ro.name = n->second;
        ro.profile = options.contains("profile");
        if (const auto n = options.find("profile-lines"); n != options.end()) ro.profile_lines = n->second;
        if (const auto n = options.find("profile-hz"); n != options.end()) ro.sampler.hz = parse_profile_hz(n->second);
        if (const auto n = options.find("profile-seconds"); n != options.end())
            ro.sampler.max_seconds = decimal_number(n->second, "--profile-seconds");
        if (!(ro.sampler.max_seconds >= 1 && ro.sampler.max_seconds <= 3600))
            usage_error("run --profile-seconds wants a buffer of 1 to 3600 seconds");
        ro.sampler.render_thread = !options.contains("no-profile-render");
        ro.fingerprint = !options.contains("no-fingerprint");
        ro.zones = !options.contains("no-zones");
        if (const auto n = options.find("hash-presents"); n != options.end()) {
            std::string list = n->second;
            std::ranges::replace(list, ',', ' ');
            std::istringstream tokens(list);
            std::string token;
            while (tokens >> token) ro.hash_presents.push_back(whole_number(token, "--hash-presents"));
        }
        ro.knowledge = paths.knowledge;
        ro.warp = options.contains("warp");
        recorder = std::make_unique<perf::Recorder>(ro);
        if (program.services.frame_limit == 0 || program.services.frame_limit > recorder->last_present())
            program.services.frame_limit = recorder->last_present();
        program.services.hash_frames = recorder->hash_presents();
        program.on_finish = [&recorder](system::Services& services) { recorder->collect(services); };
        perf::g_recorder.store(recorder.get());
    }
    // The VU1 reference machine (p3fes-tool only, src/diagnostics/vu1_machine.h): with --vu-census every VIF1 transfer the
    // game starts runs through it as the console would, and the report lists the microprograms that ran
    // (knowledge/vu1_programs.md, "The reference machine").
    // With --vu-check the kicks of each frame are also compared with the renderer's vertex shader model (vu1_compare.h).
    std::unique_ptr<vu1check::Machine> vu1;
    std::unique_ptr<vu1check::Compare> vu1_compare;
    const bool execute_vu = options.contains("vu-census") || options.contains("vu-check") || options.contains("vu-listing");
    if (execute_vu || options.contains("vu-usage")) {
        vu1 = std::make_unique<vu1check::Machine>();
        vu1->set_running(execute_vu);
        if (options.contains("vu-check")) {
            vu1_compare = std::make_unique<vu1check::Compare>();
            const auto number = [&](const char* key) -> u64 {
                const auto it = options.find(key);
                return it == options.end() ? 0 : std::stoull(it->second);
            };
            vu1_compare->set_window(number("vu-check-from"), number("vu-check-every"),
                                    options.contains("vu-check-length") ? std::max<u64>(2, number("vu-check-length")) : 12);
            vu1->set_running(vu1_compare->machine_needed_after(0));
        }
        vu1->enable_listing(options.contains("vu-listing"));
        vu1->capture_constants(options.contains("vu-dump-constants"));
        program.services.transfer_observer = [&vu1, &vu1_compare, execute_vu](u32 path, u32 address, u32 qwords, u32) {
            if (path == 2 && execute_vu) return vu1->send_gif(address, qwords); // GIF (PATH3): the register writes (XYOFFSET)
            if (path != 1) return;                                // VIF1
            if (qwords) vu1->send_normal(address, qwords);
            else vu1->send_chain(address);
            if (!vu1_compare) vu1->take_kicks();
        };
        if (vu1_compare)
            program.services.present_observer = [&vu1, &vu1_compare](const graphics::DrawList& list) {
                vu1_compare->add_frame(list);
                vu1_compare->compare(vu1->take_kicks());
                vu1->set_running(vu1_compare->machine_needed_after(vu1_compare->presents_seen()));
            };
    }
    FrameAudit timing, reference;
    const bool compare = options.contains("check-timing");
    if (compare && (!options.contains("frame-audit") || !program.services.tick_limit || !program.services.fps_millihz ||
                    program.services.frame_limit || vu1))
        usage_error("run --check-timing needs --frame-audit, --ticks and --fps without --frames, --perf-capture or --vu-check");
    if (const auto it = options.find("frame-audit"); it != options.end()) {
        audit = &timing;
        timing.trace_motion = options.contains("motion-trace");
        if (!it->second.empty()) timing.first = whole_number(it->second, "--frame-audit");
        program.services.audit_from = timing.first;
        program.services.store_observer = [](u32 a, u32 bytes, u32 pc, u32 value) { audit->store(a, bytes, pc, value); };
        program.services.call_observer = [](u32 target, u32 pc) { audit->call(target, pc); };
        program.services.present_observer = [previous = program.services.present_observer](const graphics::DrawList& list) {
            audit->present(list);
            if (previous && !cpu::g_frame_fraction) previous(list);
        };
        if (!recorder) program.on_finish = [](system::Services& s) { audit->audio_hash = s.audio->mixer.hash_hex(); };
    }
    std::string render_error; // the first list that failed: the pictures after it may be incomplete
    program.on_finish = [&render_error, next = program.on_finish](system::Services& s) {
        if (auto* renderer = s.graphics.renderer.get()) {
            renderer->wait_idle();
            render_error = renderer->first_error();
        }
        if (next) next(s);
    };
    std::optional<system::ProgramOutcome> original;
    if (compare) {
        reference.first = timing.first;
        audit = &reference;
        auto base = program;
        base.services.render = false;
        base.services.fps_millihz = 0;
        base.services.audio_capture.clear();
        original = system::run_program(image, module.table, module.count, module.entry, base);
        audit = &timing;
    }
    system::ProgramOutcome outcome =
        system::run_program(image, module.table, module.count, module.entry, program);
    audit = nullptr;
    perf::g_recorder.store(nullptr);
    const system::RunResult& r = outcome.result;
    std::optional<perf::CaptureData> capture;
    if (recorder) {
        capture = recorder->finish();
        capture->detail = true;
        write_text(paths.local / "reports" / std::format("perf_{}.json", recorder->options().name), perf::capture_json(*capture));
    }

    std::vector<std::string> differences;
    if (original) {
        differences = timing.differences(reference);
        if (!original->result.stop || original->result.stop->reason != StopReason::Frames ||
            original->result.cycles != r.cycles) differences.emplace_back("original run or clock");
    }
    // The checks of the run besides how it ended.
    std::vector<std::string> failures;
    if (!differences.empty()) failures.emplace_back("the frame rate changed the original timing (timing_differences)");
    if (!render_error.empty()) failures.push_back("the renderer: " + render_error);
    if (capture && !capture->complete) failures.emplace_back("the run ended before the capture's window was complete");
    if (execute_vu) failures.append_range(vu1check::failures(*vu1, vu1_compare.get()));
    const bool clean = failures.empty() && r.stop && ((r.stop->reason == StopReason::Exit && r.stop->arg0 == 0) ||
                                  (r.stop->reason == StopReason::Frames && (program.services.frame_limit || program.services.tick_limit)));
    out.begin_object();
    out.field("ok", clean);
    if (!failures.empty()) {
        out.key("failures").begin_array();
        for (const auto& failure : failures) out.value(failure);
        out.end_array();
    }
    if (options.contains("mods")) mods::report(loaded_mods, out.key("mods"));
    out.field("ended", r.stop ? stop_reason_name(r.stop->reason) : "no_stop");
    out.field("entry", "0x00100008").field("host_seconds", outcome.seconds);
    out.field("watchdog_fired", outcome.watchdog_fired);
    if (original) {
        out.key("timing_differences").begin_array();
        for (const auto& d : differences) out.value(d);
        out.end_array();
    }
    if (options.contains("frame-audit")) timing.report(out);
    if (capture) {
        // The report carries the summary; the file perf_<name>.json has the per-present rows and the profile.
        perf::CaptureData brief = *capture;
        brief.detail = false;
        brief.has_profile = false;
        const std::string text = perf::capture_json(brief);
        out.key("perf").json(std::string_view(text).substr(0, text.size() - 1));
        out.field("perf_file", std::format("data/local/reports/perf_{}.json", recorder->options().name));
    }

    out.key("virtual_time").begin_object();
    out.field("ee_cycles", r.cycles);
    out.field("seconds", static_cast<double>(r.cycles) / static_cast<double>(system::kEeHz));
    out.field("vertical_blanks", r.vblanks);
    out.end_object();

    out.key("kernel").begin_object();
    out.field("kernel_calls", r.kernel_calls).field("thread_switches", r.thread_switches);
    out.field("interrupts_delivered", r.interrupts_delivered);
    out.field("interrupts_with_no_handler", r.interrupts_unhandled);
    out.field("handler_chains_stopped", r.handler_chains_stopped);
    out.field("safe_point_slow_paths", r.slow_safe_points).field("timer_events", r.events_run);
    out.field("alarms_fired", r.alarms_fired).field("tlb_entries_set", r.tlb_entries_set);
    out.field("intc_mask", hex32(r.intc_mask)).field("dmac_mask", hex32(r.dmac_mask));
    out.field("gs_imr", std::format("0x{:016x}", r.gs_imr)).field("osd_config", hex32(r.osd_config));
    out.key("timers").begin_array();
    for (size_t i = 0; i < r.timers.size(); ++i) {
        const system::TimerState& t = r.timers[i];
        if (!t.loads && !t.stores) continue;
        out.begin_object().field("timer", i).field("mode", hex32(t.mode)).field("comp", t.comp).field("hold", t.hold);
        out.field("loads", t.loads).field("stores", t.stores).field("overflow_interrupts", t.overflow_interrupts);
        out.end_object();
    }
    out.end_array();
    out.key("display").begin_object();
    out.field("configured", r.display.configured).field("interlace", r.display.interlace);
    out.field("mode", r.display.mode).field("frame", r.display.frame).field("fields", r.display.fields);
    out.end_object();
    out.end_object();

    if (!outcome.services_json.empty())
        out.key("services").json(std::string_view(outcome.services_json).substr(0, outcome.services_json.size() - 1));
    if (vu1) {
        // The reference machine captures the upload identity at each invocation.
        out.key("vu1_census").begin_object();
        out.field("chains", vu1->chains()).field("vif_unsupported", vu1->vif_unsupported());
        out.field("problem", vu1->last_problem());
        out.key("usage").begin_array();
        for (const auto& [header, s] : vu1->usage()) {
            out.begin_object().field("upload", hex32(header)).field("path", render::vu1::program(header).name());
            out.field("loads", s.loads).field("starts", s.starts).field("resumes", s.resumes).end_object();
        }
        out.end_array();
        out.key("programs").begin_array();
        for (const auto& [entry, s] : vu1->programs()) {
            out.begin_object().field("start", entry.second).field("code_from", hex32(s.source));
            if (entry.first)
                out.field("upload", hex32(entry.first)).field("load_address", 0u).field("entry_in_upload", entry.second);
            out.field("runs", s.runs).field("kicks", s.kicks).field("vertices", s.vertices).field("cycles", s.cycles);
            out.field("efu_ops", s.efu_ops).field("unsupported", s.unsupported).field("overruns", s.overruns);
            out.end_object();
        }
        out.end_array();
        out.end_object();
    }
    if (vu1_compare) {
        out.key("vu1_check");
        vu1_compare->report(out);
    }
    if (vu1 && options.contains("vu-listing")) {
        // Per entry point, every instruction it executed, in address order: pc, where the code came from, how often it ran.
        std::string text;
        for (const auto& [entry, lines] : vu1->listing()) {
            text += std::format("upload {} entry {} ({} instructions executed)\n", hex32(entry.first), entry.second, lines.size());
            for (const auto& [pc, x] : lines)
                text += std::format("  {:4} {:08x} {:9}  {}\n", pc, x.source, x.count,
                                    vu::disassemble(vu::decode(static_cast<u32>(x.code), static_cast<u32>(x.code >> 32)), pc));
        }
        write_text(paths.local / "reports" / "vu1_listing.txt", text);
        out.field("vu1_listing", "data/local/reports/vu1_listing.txt");
    }
    out.key("threads").begin_array();
    for (const system::ThreadSnapshot& t : r.threads) {
        out.begin_object().field("id", t.id).field("state", t.state).field("priority", t.priority);
        out.field("initial_priority", t.initial_priority).field("entry", hex32(t.entry));
        out.field("stack", hex32(t.stack)).field("stack_size", hex32(t.stack_size));
        if (!t.wait.empty()) out.field("waiting_on", t.wait).field("wait_id", t.wait_id);
        out.field("wakeups", t.wakeups).field("last_pc", hex32(t.pc)).field("current", t.current);
        out.end_object();
    }
    out.end_array();
    out.key("interrupt_handlers").begin_array();
    for (const system::HandlerSnapshot& h : r.handlers)
        out.begin_object()
            .field("kind", h.kind)
            .field("cause", h.cause)
            .field("id", h.id)
            .field("function", hex32(h.function))
            .field("enabled", h.enabled)
            .end_object();
    out.end_array();
    out.key("kernel_calls_made").begin_array();
    for (const auto& [name, count] : r.kernel_call_counts)
        out.begin_object().field("name", name).field("count", count).end_object();
    out.end_array();

    if (r.stop) {
        const std::string report = stop_report_json(*r.stop, r.context ? &*r.context : nullptr);
        out.key("stop").json(std::string_view(report).substr(0, report.size() - 1));
        const u32 where = r.stop->function ? r.stop->function : r.stop->pc;
        if (where || r.stop->caller) {
            std::println(stderr, "Naming the functions involved in the stop");
            const ee::Analysis analysis(image);
            const auto named = identify_functions(analysis);
            if (where) describe_function(out, "function", analysis, named, where);
            if (r.stop->caller >= 8 && !(r.stop->caller & 3))
                describe_function(out, "caller_function", analysis, named, r.stop->caller - 8);
        }
    }
    out.end_object();
    if (r.stop && r.stop->reason == StopReason::HostError) return 3;
    return clean ? 0 : 1;
}

#endif

}  // namespace

u64 whole_number(std::string_view text, std::string_view what) {
    u64 n = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (error != std::errc{} || end != text.data() + text.size()) usage_error("{} wants a whole number, not '{}'", what, text);
    return n;
}

double decimal_number(std::string_view text, std::string_view what) {
    double n = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (error != std::errc{} || end != text.data() + text.size() || !(n >= 0 && std::isfinite(n)))
        usage_error("{} wants a number of 0 or more, not '{}'", what, text);
    return n;
}

double parse_profile_hz(std::string_view text) {
    const double hz = decimal_number(text, "--profile-hz");
    if (!(hz >= 1 && hz <= 10000)) usage_error("--profile-hz wants a rate from 1 to 10000 Hz, not '{}'", text);
    return hz;
}

render::Filters parse_filters(const std::map<std::string, std::string>& options) {
    const auto level = [&](const char* key, const auto& levels) {
        const auto it = options.find(key);
        if (it == options.end()) return 1;
        std::string choices;
        for (int n : levels) {
            if (it->second == std::to_string(n)) return n;
            choices += std::format(" {}", n);
        }
        usage_error("--{} expects one of{}, got '{}'", key, choices, it->second);
    };
    return {static_cast<u16>(level("anisotropy", render::kAnisotropy)),
            static_cast<u8>(level("msaa", render::kMsaa)), options.contains("fxaa")};
}

int run_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    if (const auto it = options.find("selftest"); it != options.end()) {
        const bool draws = it->second == "render" || it->second == "all";
        for (const auto& [name, value] : options)
            if (name != "selftest" && name != "headless" && name != "iso" && !(name == "warp" && draws))
                usage_error("run --selftest {} does not use --{}", it->second, name);
        if (it->second == "fault") return fault_selftest(out);
        if (it->second == "threads") return thread_selftest(out);
        if (it->second == "services") return services_selftest(paths, out);
        if (it->second == "graphics") return graphics_selftest(paths, out);
        if (it->second == "render") return render_selftest(paths, options.contains("warp"), out);
        if (it->second == "audio") return audio_selftest(paths, out);
        if (it->second == "cards") return cards_selftest(paths, out);
        if (it->second == "input") return input_selftest(out);
        if (it->second == "play") return play_selftest(paths, out);
        if (it->second == "all") {
            JsonWriter fault, threads, services, graphics, render, audio, cards, input, play;
            const int a = fault_selftest(fault);
            const int b = thread_selftest(threads);
            const int d = services_selftest(paths, services);
            const int e = graphics_selftest(paths, graphics);
            const int f = render_selftest(paths, options.contains("warp"), render);
            const int g = cards_selftest(paths, cards), h = input_selftest(input), i = play_selftest(paths, play);
            const int j = audio_selftest(paths, audio);
            const bool all = a == 0 && b == 0 && d == 0 && e == 0 && f == 0 && g == 0 && h == 0 && i == 0 && j == 0;
            out.begin_object().field("ok", all);
            out.key("fault").json(std::string_view(fault.text()).substr(0, fault.text().size() - 1));
            out.key("threads").json(std::string_view(threads.text()).substr(0, threads.text().size() - 1));
            out.key("services").json(std::string_view(services.text()).substr(0, services.text().size() - 1));
            out.key("graphics").json(std::string_view(graphics.text()).substr(0, graphics.text().size() - 1));
            out.key("render").json(std::string_view(render.text()).substr(0, render.text().size() - 1));
            out.key("audio").json(std::string_view(audio.text()).substr(0, audio.text().size() - 1));
            out.key("cards").json(std::string_view(cards.text()).substr(0, cards.text().size() - 1));
            out.key("input").json(std::string_view(input.text()).substr(0, input.text().size() - 1));
            out.key("play").json(std::string_view(play.text()).substr(0, play.text().size() - 1));
            out.end_object();
            return all ? 0 : 1;
        }
        usage_error("run --selftest knows: fault, threads, services, graphics, render, audio, cards, input, play, all");
    }
    // An option that only another one uses, given alone, would be ignored without a word.
    constexpr std::pair<const char*, const char*> kNeeds[] = {
        {"perf-name", "perf-capture"}, {"profile", "perf-capture"}, {"profile-lines", "perf-capture"},
        {"profile-hz", "perf-capture"}, {"profile-seconds", "perf-capture"}, {"no-profile-render", "perf-capture"},
        {"hash-presents", "perf-capture"}, {"no-fingerprint", "perf-capture"}, {"no-zones", "perf-capture"},
        {"motion-trace", "frame-audit"}, {"check-timing", "frame-audit"}, {"fps-from", "fps"},
        {"vu-check-from", "vu-check"}, {"vu-check-every", "vu-check"}, {"vu-check-length", "vu-check"},
        {"vu-dump-constants", "vu-check"}};
    for (const auto& [name, needed] : kNeeds)
        if (options.contains(name) && !options.contains(needed)) usage_error("run --{} needs --{}", name, needed);
#if P3FES_HAVE_GUEST
    return run_guest_program(paths, options, out);
#else
    (void)paths;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#endif
}

}  // namespace p3fes
