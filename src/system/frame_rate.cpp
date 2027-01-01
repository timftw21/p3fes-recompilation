#include "system/frame_rate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "cpu/guest.h"
#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {
namespace {

constexpr u32 kActiveTasks = 0x007d2cf0 - 0x4c74;
constexpr u32 kRunTask = 0x00193ec0;
constexpr u32 kShowRaster = 0x00199140;

struct Motion {
    u32 remaining_yaw = 0;
    u32 panel_remaining = 0;
    u32 sprite_index = 0;
    u16 fade_state = 0;
    u32 raster = 0, lock_mode = 0;
    std::array<u32, 64> shadow_models;
    u32 shadow_count = 0;
};
Motion* motion_step = nullptr; // installed only on the EE thread while drawing a display step

// CardEff (0x003a0e90) also runs scripts, starts sounds and creates tasks. Its
// drawing task shares the same block. Advance just the active visual field there
// using the controller's limits and its 0x003983a0 delay test.
void sample_card(u32 task, float fraction) {
    const u32 card = rd32(task + 0x3c) + 0x94;
    const auto fade = [&](u32 offset, int step, int limit) {
        const int start = guest_read<int>(card + offset);
        const int end = step > 0 ? std::min(start + step, limit) : std::max(start + step, limit);
        // Truncate the elapsed delta. Truncating the final alpha instead rounds a
        // fade-out up to a whole Im2D opacity step on the first sample.
        guest_write(card + offset, start + static_cast<int>((end - start) * fraction));
    };
    const auto turn = [&](u32 offset, float step, float limit) {
        const float start = guest_read<float>(card + offset);
        guest_write(card + offset, start + std::min(step, limit - start) * fraction);
    };
    switch (rd32(card)) {
    case 11: fade(0xc, 4, 128); break;
    case 14:
        if (rd32(card + 0x40) >= rd32(card + 0x44)) fade(8, 3, 255);
        break;
    case 15: turn(0x14, 8, 90); break;
    case 16: turn(0x14, 4, 180); break;
    case 21: { // tint changes before the second turn
        const int tint = guest_read<u8>(card + 0x1d);
        const int next = std::max(tint - 6, 14);
        const auto value = static_cast<u8>(tint + static_cast<int>((next - tint) * fraction));
        guest_write(card + 0x1d, value);
        guest_write(card + 0x1e, value);
        if (next < 160) turn(0x18, 12, 180);
        break;
    }
    case 22:
        if (rd32(card + 0x40) >= rd32(card + 0x44)) turn(0x18, 12, 180);
        break;
    case 24: fade(0x28, 16, 180); break;
    case 25: case 27: fade(8, -4, 0); break;
    case 31: fade(0xc, rd32(card + 0xc) < 4 ? -4 : -2, 0); break;
    }
}

// The active list contains both update and draw tasks. Keep input edges, script commands, task
// lifetime, sound, file access and the flip on the original tick. See knowledge/frame_rate.md.
bool continuous(u32 task, u32 function) {
    switch (function) {
    case 0x00111610: // Maestro states 0..3 load and prepare the artwork. Only state 4 draws it.
        return rd32(rd32(task + 0x3c)) == 4;
    case 0x0041e830: // run the visual tail only (emit_function.cpp), once the window exists
        return rd32(rd32(task + 0x3c) + 0x3ac) != 0;

    case 0x001a8db0: // queue EPL before its render passes
    case 0x001ad2f0: // collision solver
    case 0x001d5220: // camera follows the integrated position
    case 0x001d5f90: // camera return
    case 0x001e05b0: // pad task sets up the character's heading and motion clip
    case 0x001e13f0: // rotate the character
    case 0x001ef7f0: // results and level-up layouts only
    case 0x001f2300: // Shuffle Time artwork, without input or card selection
    case 0x001fd890: // battle panel
    case 0x00265dc0: // opening and title animation
    case 0x0027cc30: // battle paths and camera, without the turn and command scripts
    case 0x003a8440: // message panel and cursor only
    case 0x003bccb0: // scene transforms only
    case 0x00421330: // save window animation
        return true;

    case 0x0010a5a0: // AFS
    case 0x0010a860: // Sofdec
    case 0x00119aa0: case 0x0011b0b0: // menu sprite and portrait loaders
    case 0x00188690: case 0x001923b0: case 0x001927b0: // startup and file loading
    case 0x003c89a0: // message assist
    case 0x003cfe50: // portrait bank loads and commands
        return false;
    default: {
        const u32 priority = rd32(task + 0x20);
        return priority >= 2068 && priority < 7396;
    }
    }
}

} // namespace

// Save each touched block just once, including aliases. No copying or scanning the RAM image per
// frame. The game's renderer builds a self-contained draw list before these writes are discarded.
struct FrameRate::Journal {
    std::vector<GraphicsState::WideCamera> wide_cameras;
    // Menu entry can queue sprites and Maestro meshes before the scheduler starts. Resource operations
    // travel with the first list only. Keep the draw commands for the other samples
    // and the committed pass, without copying upload data or reusing a rendered image.
    graphics::DrawList prefix;
    static void copy_geometry(graphics::DrawList& dest, const graphics::DrawList& source) {
        dest.vertices = source.vertices;
        dest.states = source.states;
        dest.meshes = source.meshes;
        dest.local_lights = source.local_lights;
        dest.fills = source.fills;
        dest.normals = source.normals;
        dest.skin = source.skin;
        dest.bones = source.bones;
        dest.cached = source.cached;
        dest.cached_vertices = source.cached_vertices;
        dest.draws = source.draws;
        dest.state_changes = source.state_changes;
    }
    bool save_prefix(const graphics::DrawList& list) {
        using graphics::Cmd;
        prefix.commands.clear();
        for (const auto& cmd : list.commands) {
            if (cmd.op == Cmd::CreateTexture || cmd.op == Cmd::CreatePalette || cmd.op == Cmd::Upload) continue;
            if (cmd.op != Cmd::Clear && cmd.op != Cmd::SetState && cmd.op != Cmd::Draw &&
                cmd.op != Cmd::DrawMesh && cmd.op != Cmd::DrawFill && cmd.op != Cmd::DrawCached) return false;
            prefix.commands.push_back(cmd);
        }
        copy_geometry(prefix, list);
        return true;
    }
    void restore_prefix(graphics::DrawList& list) const {
        list.commands.insert(list.commands.end(), prefix.commands.begin(), prefix.commands.end());
        copy_geometry(list, prefix);
    }

    static constexpr u32 block = cpu::kJournalBlock;
    static constexpr u32 count = (layout::kRamSize + layout::kScratchpadSize + layout::kVu0MicroSize +
                                   layout::kVu0DataSize) / block;
    std::unique_ptr<u8[]> saved = std::make_unique_for_overwrite<u8[]>(count * block);
    std::array<u32, count> saved_block{};
    std::array<u32, count> touched;
    u32 used = 0;

    static u32 index(u32 address) {
        u32 offset;
        if (layout::ram_offset(address, offset)) return offset / block;
        constexpr u32 ram = layout::kRamSize, spr = layout::kScratchpadSize;
        if (address - layout::kScratchpad < spr) return (ram + address - layout::kScratchpad) / block;
        if (address - layout::kVu0Micro < layout::kVu0MicroSize)
            return (ram + spr + address - layout::kVu0Micro) / block;
        if (address - layout::kVu0Data < layout::kVu0DataSize)
            return (ram + spr + layout::kVu0MicroSize + address - layout::kVu0Data) / block;
        return count; // the original access will fault
    }
    void save(u32 address) {
        const u32 i = index(address);
        if (i == count || saved_block[i]) return;
        address &= ~(block - 1);
        saved_block[i] = used + 1;
        touched[used] = address;
        std::memcpy(saved.get() + used++ * block, guest_ptr(address), block);
    }
    void restore() {
        while (used) {
            const u32 address = touched[--used];
            std::memcpy(guest_ptr(address), saved.get() + used * block, block);
            saved_block[index(address)] = 0;
        }
    }
    static inline Journal* active = nullptr;
    static void store(u32 address, u32 bytes, u32, u32) {
        // Most guest stores hit a block saved earlier in this same display pass.
        if (address < layout::kRamSize && bytes <= block - address % block && active->saved_block[address / block])
            return;
        const u64 end = u64{address} + bytes;
        for (u64 a = address & ~(block - 1); a < end; a += block) active->save(static_cast<u32>(a));
    }
};

// The journal holds the starting values even when a controller has written a
// component several times while evaluating the current keyframe.
u32 FrameRate::previous_word(u32 address) {
    const auto& j = *Journal::active;
    const u32 i = Journal::index(address);
    if (i == Journal::count || (address & 3)) return rd32(address);
    const u32 slot = j.saved_block[i];
    if (!slot) return rd32(address);
    u32 value;
    std::memcpy(&value, j.saved.get() + (slot - 1) * Journal::block + address % Journal::block, sizeof(value));
    return value;
}

void motion::battle_pose(u32 unit, bool camera) {
    const float phase = cpu::g_frame_fraction;
    if (phase == 1.f) return;
    if (camera) {
        unit = rd32(0x007d2cf0 - 0x4904);
        if (rd32(unit + 0xf8) <= 1) return; // first frame of a new shot
    }
    const u32 pos = unit + (camera ? 0xbc : 4), rot = unit + (camera ? 0xc8 : 0x1c);
    const auto previous = [](u32 a) { return cpu::as<float>(FrameRate::previous_word(a)); };
    // The battle effects pass can move a unit after its model was placed
    // (0x27f650). Flag 0x04 remains set until the next transform at 0x286838.
    // Start from the model's translation, removing the offset added at 0x286958.
    const bool pending = !camera && (FrameRate::previous_word(unit + 0x98) & 6) == 6;
    const u32 model = pending ? rd32(unit + 0x9f4) : 0;
    const auto sample = [&](u32 a, float start) {
        const float end = guest_read<float>(a);
        if (start != end) guest_write(a, start + (end - start) * phase);
    };
    for (u32 i = 0; i < 12; i += 4) {
        const float start = model ? previous(model + 0x30 + i) - previous(unit + 0x10 + i) : previous(pos + i);
        sample(pos + i, start);
    }
    if (camera) sample(unit + 0xd8, previous(unit + 0xd8));
    // Quaternions q and -q describe the same rotation. Take the short arc,
    // then restore unit length before the game's quaternion-to-matrix code.
    float dot = 0;
    bool changed = false;
    for (u32 i = 0; i < 16; i += 4) {
        const float a = previous(rot + i), b = guest_read<float>(rot + i);
        dot += a * b;
        changed |= a != b;
    }
    if (!changed) return;
    float q[4], norm = 0;
    for (u32 i = 0; i < 4; ++i) {
        const u32 a = rot + 4 * i;
        q[i] = previous(a) * (1.f - phase) + guest_read<float>(a) * (dot < 0 ? -phase : phase);
        norm += q[i] * q[i];
    }
    if (norm > 0) {
        const float scale = 1.f / std::sqrt(norm);
        for (u32 i = 0; i < 4; ++i) guest_write(rot + 4 * i, q[i] * scale);
    }
}

u32 motion::camera_turn(u32 degrees) {
    const u32 applied = cpu::frame_step(degrees);
    u8 flags = 0;
    motion_step->remaining_yaw = cpu::fastf::sub(degrees, applied, flags);
    return applied;
}

u32 motion::steering_reference(u32 yaw) {
    // The pad reads the already rotated camera. Use the entire input for the turn command
    // or the rotation task will scale the camera part of the angle a second time.
    if (!motion_step->remaining_yaw) return yaw;
    u8 flags = 0;
    return cpu::fastf::add(yaw, motion_step->remaining_yaw, flags);
}

void motion::steer(u32 pad) {
    // The game has already saved the signed shortest turn at +0x54. Queue it as a one-tick
    // rotation after the pad's stop-and-turn check, so the player keeps running.
    const u32 turn = rd32(rd32(pad + 0x50) + 0x3c);
    wr32(turn + 0x40, 1);
    wr32(turn + 0x58, 0);
    wr32(turn + 0x5c, 1);
}

u32 motion::transition_phase(u32 phase, u32 clip) {
    // The game evaluates the run/idle transition *before* advancing its clock. Supply the
    // elapsed part of that increment to RenderWare without advancing the stored clock twice.
    const u16 duration = guest_read<u16>(clip + 0x18);
    if (!duration) return phase;
    constexpr u32 one = std::bit_cast<u32>(1.f);
    u8 flags = 0;
    const u32 step = cpu::fastf::div(one, std::bit_cast<u32>(static_cast<float>(duration)), flags);
    const u32 advanced = cpu::fastf::add(phase, cpu::frame_step(step), flags);
    return std::bit_cast<float>(advanced) > 1.f ? one : advanced;
}

// The bank resets age to zero on the last step and may immediately accept another
// command. Save the age used by its opacity setter, including that last step.
void motion::portrait_clock(u32 bank) {
    auto& rate = services().frame_rate;
    const u16 slot = guest_read<u16>(bank + 8);
    if (slot >= rate.portraits.size()) return;
    rate.portraits[slot] = {graphics_state().presents + 1, guest_read<u16>(bank), guest_read<u16>(bank + 0x10),
                           guest_read<u16>(bank + 2) == 2};
}

void FrameRate::Portrait::sample(u32 slot, float fraction) const {
    // 0x003cfb50 slides 32 pixels over five ticks on entry and fades in both
    // directions. Bit 5 suppresses the slide and bit 8 selects the left side.
    if (!age || age > 5) return;
    const u32 sprite = 0x007e2680 + slot * 0x670;
    const float progress = (age - 1.f + fraction) / 5.f;
    guest_write<u8>(sprite + 0x523, static_cast<u8>(255.f * (entering ? progress : 1.f - progress)));
    if (entering && !(flags & 0x20))
        guest_write<float>(sprite + 0xc, flags & 0x100 ? -158.f + 32.f * progress : 288.f - 32.f * progress);
}

// The map and Tartarus menus post positions and transparency after 2D Draw
// Begin drains the list. The terminal also issues individual draws from
// temporary sprites. Sample only the matching draw's inputs, then restore
// them for any subsequent uses of this sprite in the same pass.
void motion::draw_queued_sprite(cpu::Context& c, cpu::GuestFn draw) {
    auto& rate = services().frame_rate;
    if (!rate.millihz) return draw(c);
    const u32 p = arg32(c, 0);
    const u32 caller = static_cast<u32>(c.gpr[31].lo);
    const u64 tick = graphics_state().presents;
    const float fraction = cpu::g_frame_fraction;
    if (!fraction) {
        if (rate.sprite_tick != tick) {
            rate.sprite_count = 0;
            rate.sprite_tick = tick;
        }
        if (rate.sprite_count < rate.sprites.size())
            rate.sprites[rate.sprite_count++] = {caller, p, rd32(p + 8), rd32(p + 12),
                guest_read<float>(p + 0x10), guest_read<float>(p + 0x14), guest_read<u8>(p + 0x18)};
        return draw(c);
    }
    const u32 i = motion_step->sprite_index++;
    if (rate.sprite_tick + 1 != tick || i >= rate.sprite_count) return draw(c);
    const auto& prev = rate.sprites[i];
    if (prev.caller != caller || prev.address != p || prev.bank != rd32(p + 8) || prev.index != rd32(p + 12))
        return draw(c);
    const float x = guest_read<float>(p + 0x10), y = guest_read<float>(p + 0x14);
    const u8 fade = guest_read<u8>(p + 0x18);
    if (x == prev.x && y == prev.y && fade == prev.fade) return draw(c);
    guest_write(p + 0x10, prev.x + (x - prev.x) * fraction);
    guest_write(p + 0x14, prev.y + (y - prev.y) * fraction);
    guest_write<u8>(p + 0x18, static_cast<u8>(prev.fade + (fade - prev.fade) * fraction));
    draw(c);
    guest_write(p + 0x10, x);
    guest_write(p + 0x14, y);
    guest_write(p + 0x18, fade);
}

// The two status layers at 6333 have already drawn when the flash task at
// 6335 posts their complementary opacities. Capture the outgoing value.
void motion::status_fade(u32 task, bool secondary) {
    auto& fade = services().frame_rate.status_fades[secondary];
    fade = {graphics_state().presents + 1, task, guest_read<float>(rd32(task + 0x3c) + 0x128)};
}

bool motion::adjacent_keys(u32 track) {
    const u32 a = rd32(track + 0x10), b = rd32(track + 0x14);
    if (!a || !b) return false;
    const float start = guest_read<float>(a), end = guest_read<float>(b);
    // Use the same tick and time tolerance as Maestro (0x1119d0, 0x4b5108).
    return end > start && end - start <= guest_read<float>(0x007d2cf0 - 0x7f1c) + .0001f;
}

bool motion::shadow_pose(u32 model) {
    for (u32 i = 0; i < motion_step->shadow_count; ++i)
        if (motion_step->shadow_models[i] == model) return true;
    return false;
}

bool motion::reuse_pose(u32 model, u32 caller, bool skip_update) {
    // The two shadow passes temporarily set model flag 4, which would draw the last tick's
    // bones. Advance once here, then skip the matching update at the normal draw. Other
    // callers using flag 4 retain their original meaning.
    auto& step = *motion_step;
    if (shadow_pose(model)) return true;
    if (caller != 0x0019c9bc && caller != 0x0019cfb8) return skip_update;
    if (step.shadow_count == step.shadow_models.size()) throw cpu::FullTickRequired{0x00317a50};
    step.shadow_models[step.shadow_count++] = model;
    return false;
}

// Menu and HUD panels share the same clock. The position and opacity functions divide
// integer elapsed time by duration, including in the sine/cosine paths. Use smaller time
// units in those ratios only. Leave the task's delay, lifespan and end tests in ticks.
void motion::panel_clock(u32 panel) {
    const u32 age = rd32(panel + 0x18), delay = rd32(panel + 0x1c), end = rd32(panel + 0x20);
    // The largest numerator is 255 * elapsed. Keep it in the signed guest word.
    const bool running = delay <= age && age < end && end - delay <= 8192;
    motion_step->panel_remaining = running ? static_cast<u32>((1.f - cpu::g_frame_fraction) * 1024.f) : 0;
}

u64 motion::panel_units(u64 ticks, bool duration) {
    if (!motion_step->panel_remaining) return ticks;
    return ticks * 1024 - (duration ? 0 : motion_step->panel_remaining);
}

// The character and Persona cards compute their offsets with integer arithmetic.
// Evaluate the same distance/time ratios before the final conversion to pixels.
u32 motion::panel_slide(u64 tick, int delay, int duration, int distance) {
    const float span = static_cast<float>(duration);
    const float age = static_cast<float>(static_cast<s32>(tick) - delay - 1) + cpu::g_frame_fraction;
    const float elapsed = std::clamp(age, 0.f, span);
    return cpu::as<u32>((distance < 0 ? span - elapsed : elapsed) * static_cast<float>(std::abs(distance)) / span);
}

// Correct the 255 * age numerator, before the game's division by the fade duration.
u64 motion::fade_product(u64 product, bool screen) {
    const u64 remainder = static_cast<u64>(255.f * (1.f - cpu::g_frame_fraction));
    if (screen) {
        const u16 state = motion_step->fade_state;
        if (state == 5) return product + remainder;
        if (state != 0 && state != 2) return product;
    }
    return product > remainder ? product - remainder : 0;
}

// The day panel advances by one or twenty, or backs up by six. Use the
// actual endpoints so a clamped or stationary panel cannot restart its fade.
u64 motion::date_fade(u32 age_address) {
    const float start = static_cast<float>(FrameRate::previous_word(age_address));
    const float end = static_cast<float>(rd32(age_address));
    return static_cast<u64>(255.f * (60.f - (start + (end - start) * cpu::g_frame_fraction)));
}

// Dynamic text and menu sprites update existing textures. A display step owns its own
// write lock. The upload copies the pixels before guest memory rolls back. Readbacks,
// overlapping locks and locks that span ticks still need the committed pass.
void FrameRate::write_lock(u32 raster, u32 mode) {
    if (motion_step->raster || (mode & 3) != 1) throw cpu::FullTickRequired{0x004de0a0};
    motion_step->raster = raster;
    motion_step->lock_mode = mode;
}

u32 FrameRate::write_unlock(u32 raster) {
    if (motion_step->raster != raster) throw cpu::FullTickRequired{0x004dece0};
    motion_step->raster = 0;
    return motion_step->lock_mode;
}

void FrameRate::install(const Services& s) {
    if (s.options.live_fps || s.options.fps_millihz) journal_ = std::make_shared<Journal>();
    if (journal_ || s.options.store_observer) cpu::g_frame_hook = &begin;
}

void FrameRate::remove() {
    cpu::g_frame_hook = nullptr;
    cpu::g_store_hook = nullptr;
}

void FrameRate::begin(cpu::Context& c) {
    Services& s = services();
    auto& rate = s.frame_rate;
    const u64 tick = s.graphics.presents;
    if (tick + 1 >= s.options.audit_from) cpu::g_store_hook = s.options.store_observer;
    if (!rate.journal_ || tick < s.options.fps_from || tick == rate.last_) return;
    rate.last_ = tick;
    rate.show_tick = true;
    const u32 fps = s.options.live_fps ? s.options.live_fps->load(std::memory_order_relaxed) : s.options.fps_millihz;
    if (fps != rate.millihz) rate.remainder_ = 0;
    rate.millihz = fps;
    if (!fps) return;
    for (const MoviePlayer& movie : s.movie.players) {
        if (movie.current.decoder && (movie.state == 1 || movie.state == 2)) {
            ++rate.movies_;
            rate.millihz = 0;
            return;
        }
    }
    const u32 clears = s.graphics.current.clears;
    const bool prefix = s.graphics.list.draws != 0 || clears != 0;
    if (prefix && !rate.journal_->save_prefix(s.graphics.list)) return;
    // Express both clocks in the same integer units. At 144 Hz a tick spans 4.8048 periods.
    // Sample at 1, 2, 3, 4, then 0.1952 periods into the next tick, continuing the same clock.
    // Dividing each tick into four or five equal parts would make motion alternate speeds.
    constexpr u32 period = 30'000'000;
    const u32 span = fps * 1001;
    u32 time = period - rate.remainder_;
    rate.remainder_ = (rate.remainder_ + span) % period;
    const auto* pacer = s.kernel.options().vblank_hook;
    const u64 before = rate.outputs;
    bool drawn = true;
    // Include a shared deadline. Its shadow also needs the current pose, while the committed
    // tick must retain the game's original draw order and side effects.
    for (; time <= span && !cpu::stop_requested(); time += period) {
        // Skip a stale sample only when its successor is already due. A sample close to the
        // start of a tick must have time to run, even when the two clocks nearly coincide.
        if (pacer && pacer->frame_late(s.kernel.display().fields, time + period, span)) continue;
        drawn = rate.draw_step(c, static_cast<float>(time) / static_cast<float>(span));
        if (prefix) {
            rate.journal_->restore_prefix(s.graphics.list);
            s.graphics.current.clears = clears;
        }
        if (!drawn) break;
    }
    if (prefix) rate.journal_->prefix.cached.clear();
    // The finished tick stands in for a step that could not run, also after others of the same tick were shown.
    rate.show_tick = before == rate.outputs || !drawn;
}

bool FrameRate::draw_step(const cpu::Context& start, float fraction) {
    auto& g = graphics_state();
    cpu::Context c = start;
    c.budget = cpu::kUnlimitedBudget;
    const auto run = cpu::lookup_function(kRunTask);
    if (!run) cpu::stop(cpu::StopReason::UnknownIndirectTarget, 0x0019412c, kRunTask);
    // A partial camera sync can replace the saved 4:3 projection or remove it
    // during a mode change. Roll it back with the guest camera words.
    journal_->wide_cameras = g.wide_cameras;
    // Leave display state as the complete tick found it, including the driver's cached render states.
    struct Step {
        Journal& journal;
        GraphicsState& g;
        cpu::StoreHook hook = cpu::g_store_hook;
        graphics::GsState state = g.state, state2 = g.state2, rw = g.rw_state;
        GraphicsState::Camera camera = g.camera;
        u32 texture = g.rw_texture_raster, source = g.rw_source_blend, dest = g.rw_dest_blend;
        bool vertex = g.rw_vertex_alpha, seen = g.rw_alpha_seen;
        u64 alpha = g.rw_alpha_last;
        u32 helper = g.helper_caller, atomic = g.skin_atomic;
        std::array<DmacChannel, 2> spr = g.spr;
        Kernel& kernel = services().kernel;
        u32 pending = kernel.dmac_pending, mask = kernel.dmac_mask;
        Motion motion{};
        ~Step() {
            motion_step = nullptr;
            cpu::g_frame_fraction = 0;
            cpu::g_saved_blocks = nullptr;
            cpu::g_store_hook = hook;
            Journal::active = nullptr;
            journal.restore();
            g.wide_cameras.swap(journal.wide_cameras);
            g.state = state, g.state2 = state2, g.rw_state = rw, g.camera = camera;
            g.rw_texture_raster = texture, g.rw_source_blend = source, g.rw_dest_blend = dest;
            g.rw_vertex_alpha = vertex, g.rw_alpha_seen = seen, g.rw_alpha_last = alpha;
            g.helper_caller = helper, g.skin_atomic = atomic;
            g.spr = spr;
            kernel.dmac_pending = pending, kernel.dmac_mask = mask;
        }
    } step{*journal_, g};
    motion_step = &step.motion;
    step.motion.fade_state = guest_read<u16>(0x007d2cf0 - 0x4df4);
    Journal::active = journal_.get();
    cpu::g_saved_blocks = journal_->saved_block.data();
    cpu::g_store_hook = &Journal::store;
    cpu::g_frame_fraction = fraction;
    u32 target = 0;
    try {
        // Same dispatch, pause checks and pad masking as the full task pass. Stop before the
        // game's flip and service work. The partial frame goes straight to the native renderer.
        const auto dispatch = [&](u32 task) {
            c.gpr[4].lo = task;
            c.gpr[31].lo = 0x00194134;
            run(c);
        };
        // Some visual updates run *after* the layer that consumes them. On a display
        // step, evaluate the active clock once before its first draw.
        u32 date_update = 0, fade_update = 0, field_event = 0;
        const auto update_before_draw = [&](u32 task, u32 function, u32 priority) -> u32 {
            for (u32 next = rd32(task + 0x40); next && rd32(next + 0x20) <= priority; next = rd32(next + 0x40)) {
                if (rd32(next + 0x34) != function) continue;
                if (function == 0x0011ea20) {
                    // Only the timer phase of these three cross-fades writes the
                    // Maestro opacities. Creation, task changes and waits stay in order.
                    const u32 data = rd32(next + 0x3c), state = rd32(data);
                    if ((state != 0xc && state != 0xe && state != 0x26) || rd32(data + 4) != 2) return 0;
                }
                dispatch(next);
                return next;
            }
            return 0;
        };
        for (u32 task = rd32(kActiveTasks); task;) {
            target = rd32(task + 0x34);
            if (target == kShowRaster) {
                if (step.motion.raster) throw cpu::FullTickRequired{0x004de0a0};
                present_step(g);
                return true;
            }
            // The field event normally projects the player before RenderWare has
            // synchronized the view. Use the same camera as the model on display steps.
            if (target == 0x001c8620) field_event = task;
            if (task == date_update || task == fade_update || task == field_event || !continuous(task, target)) {
                task = rd32(task + 0x40);
                continue;
            }
            if (target == 0x00183410 && !date_update) date_update = update_before_draw(task, 0x001832c0, 7381);
            if (target == 0x00111610) {
                if (!fade_update) fade_update = update_before_draw(task, 0x0011ea20, 6335);
                for (const auto& fade : status_fades) {
                    if (fade.tick != g.presents || fade.task != task) continue;
                    const u32 opacity = rd32(task + 0x3c) + 0x128;
                    guest_write(opacity, fade.start + (guest_read<float>(opacity) - fade.start) * fraction);
                }
            }
            if (target == 0x001dcb60 && field_event && rd32(rd32(task + 0x3c))) dispatch(field_event);
            if (target == 0x003a0220) sample_card(task, fraction);
            if (target == 0x001993a0) {
                for (u32 slot = 0; slot < portraits.size(); ++slot)
                    if (portraits[slot].tick == g.presents) portraits[slot].sample(slot, fraction);
            }
            u32 previous = rd32(task + 0x44);
            dispatch(task);
            if (c.gpr[2].lo) {
                task = rd32(task + 0x40);
                continue;
            }
            // A callback can finish and unlink itself, e.g. on the last step of a
            // menu transition. The scheduler at 0x00194148 resumes from the last
            // surviving predecessor, following +0x48 when the removed task was first.
            while (previous && (rd32(previous + 0x1c) & 15) == 3) {
                const u32 before = rd32(previous + 0x44);
                if (!before) {
                    previous = rd32(previous + 0x48);
                    break;
                }
                previous = before;
            }
            task = previous ? rd32(previous + 0x40) : rd32(kActiveTasks);
        }
    } catch (const cpu::FullTickRequired& side_effect) {
        deferred_pc_ = side_effect.pc;
        deferred_task_ = target;
    }
    ++deferred_;
    // Resource registration survives in the renderer's caches, so keep the matching creates and
    // uploads for the next real draw even if the rest of this list cannot be submitted.
    g.list.discard_draws();
    g.current = {};
    return false;
}

void FrameRate::report(JsonWriter& out) const {
    if (!journal_) return;
    out.key("frame_rate").begin_object();
    out.field("target_hz", millihz / 1000.0).field("ticks", graphics_state().presents);
    out.field("additional_frames", outputs - graphics_state().presents).field("movie_ticks", movies_).field("deferred_ticks", deferred_);
    if (deferred_) out.field("last_task", std::format("0x{:08x}", deferred_task_))
                      .field("last_site", std::format("0x{:08x}", deferred_pc_));
    out.end_object();
}

} // namespace p3fes::system
