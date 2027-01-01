#pragma once
// Native implementations of guest library functions (DESIGN.txt section 3). A row of knowledge/platform-
// bindings.tsv names one of these for the guest function it replaces; `p3fes-tool recompile` turns the guest
// function into a thunk that calls it, and the body of the guest function is never run. A native reads its
// arguments from the context like the function it stands for ($a0-$a3 and $t0-$t3 under the EABI) and leaves its
// result in $v0. Calls to a bound function count as changing every register unless the row says what it writes.
//
// To bind another function: add the name to P3FES_NATIVES, define it in natives.cpp (or another file of
// src/system), and add the row.

#ifndef P3FES_MODULE
#include <span>
#include <string_view>
#endif

#include "cpu/context.h"

#define P3FES_NATIVES(X)                                                                                               \
    X(kernel_patch_noop)  /* libkernl's kernel patch installers: the native kernel has nothing to patch */             \
    X(alarm_service_init) /* libkernl's alarm service (SetAlarm on EE timer 2), on the virtual clock */                \
    X(alarm_service_start)                                                                                             \
    X(alarm_set)                                                                                                       \
    X(timer_usec_to_bus)                                                                                               \
    X(iop_sif_send_cmd) /* the SIF layer below the libraries: an IOP stop for whatever is left unbound */              \
    X(iop_sif_bind_rpc)                                                                                                \
    X(iop_sif_call_rpc)                                                                                                \
    X(sif_init_rpc) /* system/iop_sif.cpp: SIF initialisation, the IOP boot, module loads, the IOP heap, SIF DMA */    \
    X(sif_init_cmd)                                                                                                    \
    X(sif_reboot_iop)                                                                                                  \
    X(sif_sync_iop)                                                                                                    \
    X(sif_load_module)                                                                                                 \
    X(sif_init_iop_heap)                                                                                               \
    X(sif_alloc_iop_heap)                                                                                              \
    X(sif_alloc_sys_memory)                                                                                            \
    X(sif_free_iop_heap)                                                                                               \
    X(sif_set_dma)                                                                                                     \
    X(fio_open) /* libkernl's fileio client: "rom0:ROMVER" and the disc's root directory */                            \
    X(fio_close)                                                                                                       \
    X(fio_read)                                                                                                        \
    X(fio_lseek)                                                                                                       \
    X(fio_ioctl)                                                                                                       \
    X(fio_dopen)                                                                                                       \
    X(fio_dclose)                                                                                                      \
    X(fio_dread)                                                                                                       \
    X(cd_init) /* system/cdvd.cpp: libcdvd */                                                                          \
    X(cd_mmode)                                                                                                        \
    X(cd_disk_ready)                                                                                                   \
    X(cd_sync)                                                                                                         \
    X(cd_read)                                                                                                         \
    X(cd_get_error)                                                                                                    \
    X(cd_break)                                                                                                        \
    X(cd_get_disk_type)                                                                                                \
    X(cd_search_file)                                                                                                  \
    X(pad_init) /* system/pad.cpp: libpad and libdbc */                                                                \
    X(pad_port_open)                                                                                                   \
    X(pad_get_state)                                                                                                   \
    X(pad_get_req_state)                                                                                               \
    X(pad_read)                                                                                                        \
    X(pad_set_main_mode)                                                                                               \
    X(pad_info_act)                                                                                                    \
    X(pad_set_act_align)                                                                                               \
    X(pad_set_act_direct)                                                                                              \
    X(dbc_init)                                                                                                        \
    X(mc2_init) /* system/mc2.cpp: libmc2 and the memory cards */                                                      \
    X(mc2_create_socket)                                                                                               \
    X(mc2_check_async)                                                                                                 \
    X(mc2_get_info)                                                                                                    \
    X(mc2_format)                                                                                                      \
    X(mc2_stat)                                                                                                        \
    X(mc2_read)                                                                                                        \
    X(mc2_write)                                                                                                       \
    X(mc2_create_file)                                                                                                 \
    X(mc2_make_dir)                                                                                                    \
    X(sdr_remote_init) /* system/sound.cpp: libsdr and the Standard Kit */                                            \
    X(sdr_remote)                                                                                                      \
    X(sdr_remote_callback_init)                                                                                        \
    X(sk_set)                                                                                                          \
    X(sk_voice_trans)                                                                                                  \
    X(hsyn_create)                                                                                                     \
    X(hsyn_delete)                                                                                                     \
    X(sesq_create)                                                                                                     \
    X(sesq_delete)                                                                                                     \
    X(sesq_ctl)                                                                                                        \
    X(sesq_query)                                                                                                      \
    X(ps2rna_init) /* system/cri.cpp: CRI's PS2RNA */                                                                  \
    X(ps2rna_finish)                                                                                                   \
    X(ps2rna_create)                                                                                                   \
    X(ps2rna_destroy)                                                                                                  \
    X(ps2rna_set_xfer_req)                                                                                             \
    X(ps2rna_get_num_data)                                                                                             \
    X(ps2rna_get_num_room)                                                                                             \
    X(ps2rna_exec_server)                                                                                              \
    X(tty_serial_write) /* system/graphics.cpp: the graphics bindings (libgraph, libdma, the game's DMA queue) */      \
    X(gs_reset_path)                                                                                                   \
    X(gs_reset_all)                                                                                                    \
    X(dma_reset)                                                                                                       \
    X(dma_send_chain)                                                                                                  \
    X(dma_send_normal)                                                                                                 \
    X(dma_recv_normal)                                                                                                 \
    X(dma_sync)                                                                                                        \
    X(gs_put_draw_env)                                                                                                 \
    X(gs_sync_path)                                                                                                    \
    X(gs_set_store_image)                                                                                              \
    X(gs_exec_store_image)                                                                                             \
    X(sky_queue_run)                                                                                                  \
    X(sky_vsync)                                                                                                      \
    X(spr_to_memory)                                                                                                   \
    X(spr_from_memory)                                                                                                 \
    X(spr_wait)                                                                                                        \
    X(rw_raster_create) /* the RenderWare PS2 driver's device functions, observed */                                   \
    X(rw_raster_destroy)                                                                                               \
    X(rw_raster_lock)                                                                                                  \
    X(rw_raster_unlock)                                                                                                \
    X(rw_render_state_set)                                                                                             \
    X(rw_camera_begin_update) /* step 4: the device's camera functions, observed */                                   \
    X(rw_camera_end_update)                                                                                            \
    X(rw_camera_clear)                                                                                                 \
    X(rw_camera_sync)         /* RenderWare's camera sync: widescreen widens the display cameras (G-WIDE) */         \
    X(rw_packet_open)         /* which functions open a packet in the driver's buffer: the packet builders */          \
    X(rw_queue_enqueue)       /* which functions close a packet into the driver's queue */                          \
    X(rw_raster_lock_palette) /* the raster palette functions, observed */                                          \
    X(rw_raster_unlock_palette)                                                                                        \
    X(mwply_create) /* step 5: CRI Sofdec player (mwPly), system/movie.cpp */                                           \
    X(mwply_destroy)                                                                                                   \
    X(mwply_start)                                                                                                     \
    X(mwply_start_loop)                                                                                                \
    X(mwply_get_stat)                                                                                                  \
    X(mwply_set_frm_sync)                                                                                              \
    X(mwply_get_cur_frm)                                                                                               \
    X(mwply_rel_cur_frm)                                                                                               \
    X(mwply_stop_loop)                                                                                                 \
    X(movie_start_observe) /* the game's movie start wrapper 0x001023f0, observed: the path with its directory */     \
    X(rw_im2d_render_primitive)                                                                                        \
    X(rw_im2d_render_line)                                                                                             \
    X(rw_im2d_render_triangle)                                                                                         \
    X(rw_im2d_render_indexed)                                                                                          \
    X(game_menu_draw) /* the menu panel about to draw, observed for widescreen (G-WIDE) */                              \
    X(game_velvet_draw)                                                                                                \
    X(game_fusion_draw)                                                                                                \
    X(game_menu_rows)                                                                                                  \
    X(game_upload_image) /* the Atlus engine image upload to a RenderWare raster (movie frames) */ \
    X(game_mask_frame_rgb) \
    X(game_restore_frame_mask) \
    X(game_set_texture_clamp) \
    X(game_restore_texture_clamp) \
    X(rw_raster_resident) /* the driver raster upload to GS memory (0x004efa00) */ \
    X(rw_helper_enter) /* the packet helpers 0x004ec100 and 0x004f1020: who runs them */ \
    /* step 5 (RenderWare 3D), system/rw_pipelines.cpp: the PS2All pipeline's node body and callbacks, observed */ \
    X(rw_probe_4a0e00)                                                                                                 \
    X(rw_bridge_472970)                                                                                                \
    X(rw_bridge_472270)                                                                                                \
    X(rw_bridge_46e170)                                                                                                \
    X(rw_bridge_46c5b0)                                                                                                \
    X(rw_bridge_46cd90)                                                                                                \
    X(rw_bridge_46d6f0)                                                                                                \
    X(rw_bridge_4a2790) /* the bridge of the second PS2All callback set (0x006b5060, 0x006b50f0) */                \
    X(rw_bridge_ptank_node) /* PS2PTank node 0x47a710 */                                                          \
    X(rw_bridge_ptank)                                                                                             \
    X(rw_2d_font_begin) /* PS2font's input string and pen position */                                              \
    X(rw_2d_fill) /* RenderWare's 2D brush bridges (fill, stroke and font) */                                     \
    X(skin_matrices_observe) /* RenderWare's skin set-up 0x0046b510, observed: whose bones the matrix cache holds */ \

namespace p3fes::system {

#ifndef P3FES_MODULE
using NativeFn = void (*)(cpu::Context&);

struct NativeEntry {
    const char* name;
    NativeFn function;
};

std::span<const NativeEntry> native_table();
const NativeEntry* find_native(std::string_view name);
#endif

// Select the title screen instead of the opening sequence on the first startup of this run.
P3FES_API bool take_skip_opening();

// Additional display steps only (system/frame_rate.cpp). The translated code calls these
// to evaluate continuous motion without advancing gameplay or input.
namespace motion {
P3FES_API u32 camera_turn(u32 degrees);
P3FES_API u32 steering_reference(u32 yaw);
P3FES_API void steer(u32 pad);
P3FES_API u32 transition_phase(u32 phase, u32 clip);
P3FES_API void portrait_clock(u32 bank);
P3FES_API void draw_queued_sprite(cpu::Context& c, cpu::GuestFn draw);
P3FES_API void status_fade(u32 task, bool secondary);
P3FES_API bool adjacent_keys(u32 track);
P3FES_API bool shadow_pose(u32 model);
P3FES_API bool reuse_pose(u32 model, u32 caller, bool skip_update);
P3FES_API void battle_pose(u32 unit, bool camera);
P3FES_API void panel_clock(u32 panel);
P3FES_API u64 panel_units(u64 ticks, bool duration);
P3FES_API u32 panel_slide(u64 tick, int delay, int duration, int distance);
P3FES_API u64 fade_product(u64 product, bool screen);
P3FES_API u64 date_fade(u32 age_address);
} // namespace motion

// Keep profiling and its exception cleanup on the host side.
namespace profiled {
#define P3FES_DECLARE_PROFILED(name) P3FES_API void name(cpu::Context& c);
P3FES_NATIVES(P3FES_DECLARE_PROFILED)
#undef P3FES_DECLARE_PROFILED
}

namespace natives {
// The original camera window used to place 3D models in 2D menus (G-WIDE).
P3FES_API u32 layout_view_width(u32 address, u32 width);

#define P3FES_DECLARE_NATIVE(name) void name(cpu::Context& c);
P3FES_NATIVES(P3FES_DECLARE_NATIVE)
#undef P3FES_DECLARE_NATIVE
} // namespace natives

} // namespace p3fes::system
