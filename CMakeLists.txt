cmake_minimum_required(VERSION 3.30)
project(p3fes_recompilation LANGUAGES C CXX)

# Toolchain policy (DESIGN.txt section 2): the latest stable Clang/LLVM, C++23.
set(P3FES_MIN_CLANG 23)
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${P3FES_MIN_CLANG})
    message(FATAL_ERROR "Clang/LLVM ${P3FES_MIN_CLANG} or newer is required; found ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# All dependencies are ordinary includes. Avoid a separate module scan for
# every source file, including the generated translation units.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Keep a separate PCH per host target because the tool, player and core have
# different compile definitions. Only cache standard headers common to them.
set(P3FES_HOST_HEADERS
    <algorithm> <array> <atomic> <bit> <chrono> <filesystem> <format> <fstream>
    <functional> <map> <memory> <mutex> <optional> <print> <set> <span>
    <string> <string_view> <thread> <unordered_map> <vector>)

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl
    # /Z7 with line tables only: function names and sizes for the sampling profiler (p3fes-tool perf); no code changes.
    add_compile_options(/utf-8 /clang:-march=x86-64-v3 /Z7 /clang:-gline-tables-only)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    set(P3FES_WARNINGS /W4)
else()
    add_compile_options(-march=x86-64-v3)
    set(P3FES_WARNINGS -Wall -Wextra)
endif()

# ThinLTO and PGO trained on the benchmark scenarios (DESIGN.txt section 7), for release builds with clang-cl.
# P3FES_LTO: ThinLTO for the host (CPU helpers in fast releases), with three backend jobs and a local cache.
# P3FES_PGO: AUTO (the default: USE when data/local/pgo/p3fes.profdata exists, else OFF), OFF, GENERATE (an instrumented
# build that writes .profraw files: the windows-pgo-gen preset, which `Build.cmd pgo` trains on the benchmark) or USE (that
# merged profile). The profile describes the code it was trained on: after regenerating the guest code or changing the core,
# train again (`Build.cmd pgo`); a stale profile only optimizes less (its warnings are silenced), it changes no results.
option(P3FES_PACKAGE "Build the offline installer without any developer-local inputs" OFF)
if(P3FES_PACKAGE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
set(P3FES_PGO_PROFILE ${CMAKE_SOURCE_DIR}/data/local/pgo/p3fes.profdata)
set(P3FES_PGO AUTO CACHE STRING "Profile-guided optimization: AUTO, OFF, GENERATE or USE")
set_property(CACHE P3FES_PGO PROPERTY STRINGS AUTO OFF GENERATE USE)
set(P3FES_PGO_MODE ${P3FES_PGO})
if(P3FES_PACKAGE)
    set(P3FES_PGO_MODE OFF)
endif()
if(P3FES_PGO_MODE STREQUAL "AUTO")
    if(EXISTS ${P3FES_PGO_PROFILE} AND CMAKE_BUILD_TYPE STREQUAL "Release")
        set(P3FES_PGO_MODE USE)
    else()
        set(P3FES_PGO_MODE OFF)
    endif()
endif()
option(P3FES_FAST_RELEASE "Batch host sources and focus optimization on frequently executed guest functions" ON)
if(NOT WIN32 OR NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR P3FES_PACKAGE
   OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR P3FES_PGO_MODE STREQUAL "GENERATE")
    set(P3FES_FAST_RELEASE OFF)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(P3FES_LTO_DEFAULT ON)
else()
    set(P3FES_LTO_DEFAULT OFF)
endif()
option(P3FES_LTO "ThinLTO" ${P3FES_LTO_DEFAULT})
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} /clang:-print-resource-dir
                    OUTPUT_VARIABLE P3FES_CLANG_RESOURCE_DIR OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(P3FES_LTO)
        if(P3FES_FAST_RELEASE)
            # Unity groups already optimize calls within a subsystem. Use ThinLTO
            # for the CPU helpers that cross those boundaries in the game loop.
            set_property(SOURCE src/cpu/runtime.cpp src/cpu/ps2float.cpp src/cpu/vu0.cpp
                         APPEND PROPERTY COMPILE_OPTIONS -flto=thin)
        else()
            add_compile_options($<$<NOT:$<STREQUAL:$<TARGET_PROPERTY:NAME>,p3fes_guest>>:-flto=thin>)
        endif()
        if(CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED CMAKE_JOB_POOL_LINK)
            set_property(GLOBAL APPEND PROPERTY JOB_POOLS p3fes_link=1)
            set(CMAKE_JOB_POOL_LINK p3fes_link)
        endif()
        add_link_options(/opt:lldltojobs=3 /lldltocache:${CMAKE_BINARY_DIR}/lto-cache
                         /lldltocachepolicy:cache_size_bytes=8g:prune_after=168h)
    endif()
    if(NOT P3FES_PGO_MODE STREQUAL "OFF" OR P3FES_LTO)
        # Optimized with a profile or across modules, 128-bit division (unsigned __int128 in the pacer and the timers)
        # can become a call to __udivti3, which only Clang's builtins provide (the MSVC runtime has no such helper).
        set(P3FES_BUILTINS ${P3FES_CLANG_RESOURCE_DIR}/lib/windows/clang_rt.builtins-x86_64.lib)
        if(EXISTS ${P3FES_BUILTINS})
            link_libraries(${P3FES_BUILTINS})
        endif()
    endif()
    if(P3FES_PGO_MODE STREQUAL "GENERATE")
        set(P3FES_PROFILE_RUNTIME ${P3FES_CLANG_RESOURCE_DIR}/lib/windows/clang_rt.profile-x86_64.lib)
        if(NOT EXISTS ${P3FES_PROFILE_RUNTIME})
            message(FATAL_ERROR "P3FES_PGO=GENERATE needs Clang's profile runtime: ${P3FES_PROFILE_RUNTIME} was not found.")
        endif()
        add_compile_options(-fprofile-instr-generate)
        link_libraries(${P3FES_PROFILE_RUNTIME})
    elseif(P3FES_PGO_MODE STREQUAL "USE")
        if(NOT EXISTS ${P3FES_PGO_PROFILE})
            message(FATAL_ERROR "P3FES_PGO=USE needs ${P3FES_PGO_PROFILE}: run Build.cmd pgo.")
        endif()
        # A new profile changes the flags (its hash), so every object that uses it is compiled again.
        file(SHA256 ${P3FES_PGO_PROFILE} P3FES_PGO_HASH)
        string(SUBSTRING ${P3FES_PGO_HASH} 0 16 P3FES_PGO_HASH)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${P3FES_PGO_PROFILE})
        add_compile_options(-fprofile-instr-use=${P3FES_PGO_PROFILE} -Wno-profile-instr-unprofiled
                            -Wno-profile-instr-out-of-date -Wno-profile-instr-missing -Wno-backend-plugin)
        add_compile_definitions(P3FES_PGO_PROFILE_HASH=${P3FES_PGO_HASH})
    endif()
    message(STATUS "p3fes: ThinLTO ${P3FES_LTO}, PGO ${P3FES_PGO_MODE}")
endif()

# Group related files explicitly. Each group shares the cost of parsing its headers,
# while files with conflicting local names or special compile flags stay separate.
function(p3fes_sources target group)
    target_sources(${target} PRIVATE ${ARGN})
    set_source_files_properties(${ARGN} PROPERTIES UNITY_GROUP ${group})
endfunction()

# Shared core: everything both executables use.
add_library(p3fes_core STATIC)
p3fes_sources(p3fes_core audio
    src/audio/mixer.cpp
    src/audio/sound_kit.cpp
    src/audio/spu.cpp
    src/media/movie.cpp
    src/system/movie.cpp
    src/system/sound.cpp
    src/system/audio_source.cpp
)
p3fes_sources(p3fes_core common
    src/setup/compiler.cpp
    src/cpu/ps2float.cpp
    src/cpu/vu0.cpp
    src/cpu/selftest.cpp
    src/cpu/runtime.cpp
    src/cpu/stop.cpp
    src/common/bytes.cpp
    src/common/cpu.cpp
    src/common/json.cpp
    src/common/json_read.cpp
    src/common/sha256.cpp
    src/common/file.cpp
    src/cpu/arena.cpp
    src/cpu/fault.cpp
)
p3fes_sources(p3fes_core install
    src/install/assets.cpp
    src/install/disc.cpp
    src/install/install.cpp
    src/install/iop.cpp
    src/install/iso9660.cpp
    src/setup/player.cpp
    src/diagnostics/perf_capture.cpp
    src/diagnostics/perf_sampler.cpp
)
p3fes_sources(p3fes_core mods
    src/mods/textures.cpp
    src/mods/files.cpp
    src/mods/archive.cpp
    src/mods/tables.cpp
    src/mods/patches.cpp
    src/mods/zip.cpp
    src/mods/mods.cpp
    src/ui/input_map.cpp
    src/ui/settings.cpp
)
p3fes_sources(p3fes_core recomp
    src/recompiler/bindings.cpp
    src/recompiler/census.cpp
    src/recompiler/ee_analysis.cpp
    src/recompiler/elf.cpp
    src/recompiler/ps2_tables.cpp
    src/recompiler/r5900.cpp
    src/recompiler/recompile.cpp
    src/recompiler/vu.cpp
)
p3fes_sources(p3fes_core emit
    src/recompiler/emit_function.cpp
    src/recompiler/emit_insn.cpp
    src/recompiler/emit_program.cpp
    src/recompiler/emit_state.cpp
    src/recompiler/emit_tests.cpp
    src/recompiler/flags.cpp
)
p3fes_sources(p3fes_core render
    src/render/png.cpp
    src/render/renderer.cpp
    src/system/graphics.cpp
    src/system/rw_pipelines.cpp
    src/system/frame_rate.cpp
)
p3fes_sources(p3fes_core kernel
    src/system/kernel.cpp
    src/system/kernel_calls.cpp
    src/system/fiber.cpp
    src/system/pacer.cpp
    src/system/program.cpp
    src/system/timers.cpp
    src/system/console_clock.cpp
    src/system/input_script.cpp
    src/system/natives.cpp
    src/system/pad.cpp
    src/diagnostics/perf_recorder.cpp
)
p3fes_sources(p3fes_core iop
    src/system/cdvd.cpp
    src/system/cri.cpp
    src/system/iop_sif.cpp
    src/system/mc2.cpp
    src/system/memcard.cpp
    src/system/memcard_image.cpp
)
target_include_directories(p3fes_core PUBLIC src)
target_precompile_headers(p3fes_core PRIVATE ${P3FES_HOST_HEADERS})
target_include_directories(p3fes_core PRIVATE "${CMAKE_SOURCE_DIR}/third_party/xxhash")
target_compile_options(p3fes_core PRIVATE ${P3FES_WARNINGS})
if(WIN32)
    target_link_libraries(p3fes_core PUBLIC ole32)
    if(NOT P3FES_PACKAGE)
        target_compile_definitions(p3fes_core PRIVATE P3FES_EXPORT_RUNTIME=1)
        get_filename_component(compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
        file(TO_CMAKE_PATH "${P3FES_CLANG_RESOURCE_DIR}" resource_dir)
        target_compile_definitions(p3fes_core PRIVATE
            P3FES_COMPILER_BIN="${compiler_bin}" P3FES_COMPILER_INCLUDE="${resource_dir}/include")
    endif()
endif()

# miniz 3.1.2. Read ZIP mods through our own file handles, without the writer or zlib API.
add_library(p3fes_miniz STATIC
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c)
target_include_directories(p3fes_miniz PUBLIC third_party/miniz)
target_compile_definitions(p3fes_miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_DEFLATE_APIS MINIZ_NO_ZLIB_APIS)
target_link_libraries(p3fes_core PRIVATE p3fes_miniz)

# FFmpeg 8.1.3 (LGPL, static, third_party/ffmpeg): the movies' demuxer and decoders (src/media/).
set(P3FES_FFMPEG ${CMAKE_SOURCE_DIR}/third_party/ffmpeg)
target_include_directories(p3fes_core PUBLIC ${P3FES_FFMPEG}/include)
target_link_libraries(p3fes_core PUBLIC ${P3FES_FFMPEG}/lib/avformat.lib ${P3FES_FFMPEG}/lib/avcodec.lib
    ${P3FES_FFMPEG}/lib/avutil.lib ${P3FES_FFMPEG}/lib/swresample.lib bcrypt ole32 user32 dbghelp psapi)

# The renderer (src/render/): Direct3D 11 and DXGI from the Windows SDK, stb_image_write for PNG screenshots
# (third_party/stb), and its HLSL, compiled with the SDK's FXC at build time and embedded as byte arrays
# (DESIGN.txt section 2: nothing is compiled at run time).
if(WIN32)
    file(GLOB P3FES_FXC_CANDIDATES "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/fxc.exe")
    list(SORT P3FES_FXC_CANDIDATES)
    list(REVERSE P3FES_FXC_CANDIDATES)
    find_program(P3FES_FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}x64" ${P3FES_FXC_CANDIDATES})
    if(NOT P3FES_FXC)
        message(FATAL_ERROR "fxc.exe (the Windows SDK's HLSL compiler) was not found.")
    endif()
    set(P3FES_SHADER_SOURCE ${CMAKE_SOURCE_DIR}/src/render/shaders/gs.hlsl)
    set(P3FES_SHADER_DIR ${CMAKE_BINARY_DIR}/shaders)
    file(MAKE_DIRECTORY ${P3FES_SHADER_DIR})
    set(P3FES_SHADER_HEADERS "")
    # p3fes_add_shader(<header name> <variable> <profile> <entry point>)
    function(p3fes_add_shader name variable profile entry)
        set(shader_source ${P3FES_SHADER_SOURCE})
        if(ARGC GREATER 4)
            set(shader_source ${ARGV4})
        endif()
        add_custom_command(OUTPUT ${P3FES_SHADER_DIR}/${name}.h
            COMMAND ${P3FES_FXC} /nologo /T ${profile} /E ${entry} /O3 /Fh ${P3FES_SHADER_DIR}/${name}.h /Vn ${variable}
                    ${shader_source}
            DEPENDS ${shader_source} ${ARGV5}
            COMMENT "FXC ${profile} ${entry}"
            VERBATIM)
        set(P3FES_SHADER_HEADERS ${P3FES_SHADER_HEADERS} ${P3FES_SHADER_DIR}/${name}.h PARENT_SCOPE)
    endfunction()
    p3fes_add_shader(gs_vs_main g_vs_main vs_5_0 VSMain)
    p3fes_add_shader(gs_ps_main g_ps_main ps_5_0 PSMain)
    p3fes_add_shader(gs_ps_main_scaled g_ps_main_scaled ps_5_0 PSMainScaled) # the internal resolution scale (R-SCALE)
    p3fes_add_shader(gs_ps_anisotropic g_ps_anisotropic ps_5_0 PSAnisotropic)
    p3fes_add_shader(gs_ps_msaa g_ps_msaa ps_5_0 PSMSAA)
    p3fes_add_shader(gs_ps_msaa_scaled g_ps_msaa_scaled ps_5_0 PSMSAAScaled)
    p3fes_add_shader(gs_cs_resolve g_cs_resolve cs_5_0 CSResolve)
    p3fes_add_shader(gs_cs_target_view g_cs_target_view cs_5_0 CSTargetView)
    p3fes_add_shader(gs_cs_fxaa g_cs_fxaa cs_5_0 CSFXAA)
    p3fes_add_shader(gs_vs_full g_vs_full vs_5_0 VSFull)
    p3fes_add_shader(gs_ps_present g_ps_present ps_5_0 PSPresent)
    # Step 5 (RenderWare 3D): the VU1 equivalents (vertex shaders that feed gs.hlsl's pixel shader).
    set(vu_entries Fill FillParallel Stroke StrokeParallel Font FontParallel Particle ParticleSprite ParticleRotated Project)
    foreach(path Mesh TransformUV Environment Bump)
        list(APPEND vu_entries ${path} ${path}Skin ${path}Parallel ${path}ParallelSkin)
    endforeach()
    foreach(entry IN LISTS vu_entries)
        p3fes_add_shader(vu1_${entry} g_vs_${entry} vs_5_0 VS${entry}
            ${CMAKE_SOURCE_DIR}/src/render/shaders/vu1_ps2all.hlsl
            ${CMAKE_SOURCE_DIR}/src/render/shaders/vu_float.hlsli)
    endforeach()
    add_custom_target(p3fes_shaders DEPENDS ${P3FES_SHADER_HEADERS})
    add_dependencies(p3fes_core p3fes_shaders)
    target_include_directories(p3fes_core PRIVATE ${P3FES_SHADER_DIR} ${CMAKE_SOURCE_DIR}/third_party/stb)
    target_link_libraries(p3fes_core PUBLIC d3d11 dxgi)
endif()

# Schedule the player's large UI compilation alongside the diagnostic batches.
if(WIN32)
    add_executable(p3fes)
endif()
add_executable(p3fes-tool
    src/tool.cpp
    src/diagnostics/movie_command.cpp
    src/diagnostics/perf_command.cpp
    src/diagnostics/run.cpp
)
# The reference implementations and self-tests run only on request. Keep their
# compiler options separate from the translator and the benchmark runner.
add_library(p3fes_checks STATIC EXCLUDE_FROM_ALL src/diagnostics/run_selftest_render.cpp)
p3fes_sources(p3fes_checks check
    src/diagnostics/boot_plan.cpp
    src/diagnostics/cpu_bench.cpp
    src/diagnostics/cpu_command.cpp
    src/diagnostics/cpu_model.cpp
    src/diagnostics/cpu_r5900_reference.cpp
    src/diagnostics/mmi_reference.cpp
)
p3fes_sources(p3fes_checks unicorn
    src/diagnostics/cpu_unicorn.cpp
    src/diagnostics/unicorn_oracle.cpp
    src/diagnostics/run_selftest_services.cpp
)
p3fes_sources(p3fes_checks vu
    src/diagnostics/vu1_compare.cpp
    src/diagnostics/vu1_machine.cpp
    src/diagnostics/vu1_programs.cpp
    src/diagnostics/run_selftest_graphics.cpp
)
p3fes_sources(p3fes_checks play
    src/diagnostics/run_selftest_play.cpp
    src/diagnostics/run_selftest_audio.cpp
    src/diagnostics/run_selftest.cpp
)
target_link_libraries(p3fes_checks PUBLIC p3fes_core)
target_precompile_headers(p3fes_checks PRIVATE ${P3FES_HOST_HEADERS})
target_compile_options(p3fes_checks PRIVATE ${P3FES_WARNINGS})
target_link_libraries(p3fes-tool PRIVATE p3fes_core p3fes_checks)
if(NOT P3FES_FAST_RELEASE)
    target_precompile_headers(p3fes-tool PRIVATE ${P3FES_HOST_HEADERS})
endif()
target_compile_options(p3fes-tool PRIVATE ${P3FES_WARNINGS})
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # The guest window sits at 16 TiB (src/cpu/layout.h). Without high-entropy ASLR Windows keeps images, heaps
    # and stacks in the lowest 8 TiB, so the window's base stays free. Translated functions call each other with
    # native calls, so a run needs a deep stack (reserved, not committed).
    set_target_properties(p3fes-tool PROPERTIES ENABLE_EXPORTS ON)
    target_link_options(p3fes-tool PRIVATE /HIGHENTROPYVA:NO /STACK:67108864 /EXPORT:__chkstk /threads:3)
    # A PDB for the sampling profiler: its symbols name the functions (/DEBUG would otherwise turn dead-code removal off,
    # and identical-code folding would merge generated functions that the profile must tell apart).
    target_link_options(p3fes-tool PRIVATE /DEBUG /OPT:REF /OPT:NOICF)
endif()

# The guest library: the C++ that `p3fes-tool recompile --stage all` writes into data/local/generated. Without
# it everything above still builds, which is how the generator is bootstrapped.
set(P3FES_GENERATED_DIR ${CMAKE_SOURCE_DIR}/data/local/generated)
if(NOT P3FES_PACKAGE AND EXISTS ${P3FES_GENERATED_DIR}/sources.cmake)
    include(${P3FES_GENERATED_DIR}/sources.cmake)  # P3FES_GUEST_SOURCES
    include(src/recompiler/guest.cmake)
    target_link_libraries(p3fes_checks PUBLIC p3fes_guest)
    target_compile_definitions(p3fes_checks PUBLIC P3FES_HAVE_GUEST=1)
endif()

# The generated CPU check functions (`p3fes-tool recompile --stage tests`): one function per instruction form in
# reached code and per branch group, built into p3fes-tool only.
set(P3FES_TESTS_DIR ${CMAKE_SOURCE_DIR}/data/local/generated_tests)
if(NOT P3FES_PACKAGE AND EXISTS ${P3FES_TESTS_DIR}/sources.cmake)
    include(${P3FES_TESTS_DIR}/sources.cmake)  # P3FES_TEST_SOURCES
    add_library(p3fes_tests STATIC ${P3FES_TEST_SOURCES})
    target_include_directories(p3fes_tests PUBLIC ${P3FES_TESTS_DIR})
    target_link_libraries(p3fes_tests PUBLIC p3fes_core)
    target_precompile_headers(p3fes_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/cpu/guest.h)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(p3fes_tests PRIVATE ${P3FES_WARNINGS} /O2 /clang:-fwrapv /clang:-fno-strict-aliasing
                               /clang:-ffp-contract=off)
    else()
        target_compile_options(p3fes_tests PRIVATE ${P3FES_WARNINGS} -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off)
    endif()
    target_link_libraries(p3fes_checks PUBLIC p3fes_tests)
    target_compile_definitions(p3fes_checks PUBLIC P3FES_HAVE_TESTS=1)
endif()

# ---- p3fes: the game (src/play.cpp, src/ui/): SDL3 window, input, audio, Dear ImGui settings, the installer ----
if(WIN32)
    set(P3FES_UI_SHADER_DIR ${CMAKE_BINARY_DIR}/shaders)
    # p3fes_add_ui_shader(<header> <variable> <profile> <entry> <source file>)
    function(p3fes_add_ui_shader header variable profile entry source)
        add_custom_command(OUTPUT ${P3FES_UI_SHADER_DIR}/${header}.h
            COMMAND ${P3FES_FXC} /nologo /T ${profile} /E ${entry} /O3 /Fh ${P3FES_UI_SHADER_DIR}/${header}.h /Vn ${variable} ${source}
            DEPENDS ${source}
            COMMENT "FXC ${profile} ${header}"
            VERBATIM)
        set(P3FES_UI_SHADER_HEADERS ${P3FES_UI_SHADER_HEADERS} ${P3FES_UI_SHADER_DIR}/${header}.h PARENT_SCOPE)
    endfunction()
    set(P3FES_UI_SHADER_HEADERS "")
    p3fes_add_ui_shader(ui_present_vs g_ui_vs vs_5_0 VSMain ${CMAKE_SOURCE_DIR}/src/ui/shaders/ui_present.hlsl)
    p3fes_add_ui_shader(ui_present_ps g_ui_ps ps_5_0 PSMain ${CMAKE_SOURCE_DIR}/src/ui/shaders/ui_present.hlsl)
    p3fes_add_ui_shader(imgui_vs g_imgui_vs vs_4_0 main ${CMAKE_SOURCE_DIR}/src/ui/shaders/imgui_vs.hlsl)
    p3fes_add_ui_shader(imgui_ps g_imgui_ps ps_4_0 main ${CMAKE_SOURCE_DIR}/src/ui/shaders/imgui_ps.hlsl)
    add_custom_target(p3fes_ui_shaders DEPENDS ${P3FES_UI_SHADER_HEADERS})

    set(P3FES_IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
    add_library(p3fes_imgui STATIC
        ${P3FES_IMGUI_DIR}/imgui.cpp
        ${P3FES_IMGUI_DIR}/imgui_draw.cpp
        ${P3FES_IMGUI_DIR}/imgui_tables.cpp
        ${P3FES_IMGUI_DIR}/imgui_widgets.cpp
        ${P3FES_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
        ${P3FES_IMGUI_DIR}/backends/imgui_impl_dx11.cpp
        src/ui/imgui_shaders.cpp)
    add_dependencies(p3fes_imgui p3fes_ui_shaders)
    target_include_directories(p3fes_imgui PUBLIC ${P3FES_IMGUI_DIR} ${CMAKE_SOURCE_DIR}/third_party/sdl3/include)
    target_include_directories(p3fes_imgui PRIVATE ${P3FES_UI_SHADER_DIR})
    # The backend's two shaders come from FXC at build time (src/ui/imgui_shaders.cpp), not from D3DCompile at run time.
    set_source_files_properties(${P3FES_IMGUI_DIR}/backends/imgui_impl_dx11.cpp PROPERTIES COMPILE_DEFINITIONS D3DCompile=p3fes_precompiled_imgui_shader)
    target_link_libraries(p3fes_imgui PUBLIC d3d11 dxgi)

    # rcheevos 12.5.0. The player uses the client, runtime and disc identification only.
    set(RC_DIR third_party/rcheevos)
    add_library(p3fes_rcheevos STATIC
        ${RC_DIR}/src/rc_client.c
        ${RC_DIR}/src/rc_compat.c
        ${RC_DIR}/src/rc_util.c
        ${RC_DIR}/src/rc_version.c
        ${RC_DIR}/src/rapi/rc_api_common.c
        ${RC_DIR}/src/rapi/rc_api_info.c
        ${RC_DIR}/src/rapi/rc_api_runtime.c
        ${RC_DIR}/src/rapi/rc_api_user.c
        ${RC_DIR}/src/rcheevos/alloc.c
        ${RC_DIR}/src/rcheevos/condition.c
        ${RC_DIR}/src/rcheevos/condset.c
        ${RC_DIR}/src/rcheevos/consoleinfo.c
        ${RC_DIR}/src/rcheevos/format.c
        ${RC_DIR}/src/rcheevos/lboard.c
        ${RC_DIR}/src/rcheevos/memref.c
        ${RC_DIR}/src/rcheevos/operand.c
        ${RC_DIR}/src/rcheevos/richpresence.c
        ${RC_DIR}/src/rcheevos/runtime.c
        ${RC_DIR}/src/rcheevos/runtime_progress.c
        ${RC_DIR}/src/rcheevos/trigger.c
        ${RC_DIR}/src/rcheevos/value.c
        ${RC_DIR}/src/rhash/cdreader.c
        ${RC_DIR}/src/rhash/hash.c
        ${RC_DIR}/src/rhash/hash_disc.c
        ${RC_DIR}/src/rhash/md5.c)
    target_include_directories(p3fes_rcheevos PUBLIC ${RC_DIR}/include)
    target_compile_definitions(p3fes_rcheevos PUBLIC RC_CLIENT_SUPPORTS_HASH RC_HASH_NO_ROM RC_HASH_NO_ZIP RC_HASH_NO_ENCRYPTED)
    target_compile_options(p3fes_rcheevos PRIVATE /UWIN32_LEAN_AND_MEAN)

    target_sources(p3fes PRIVATE
        src/play.cpp
        src/ui/achievements.cpp
        src/ui/app.cpp
        src/ui/app_icon.cpp
        src/ui/audio_device.cpp
        src/ui/capture.cpp
        src/ui/discord.cpp
        src/ui/imgui_host.cpp
        src/ui/input_device.cpp
        src/ui/installer.cpp
        src/ui/overlay.cpp
        src/ui/presenter.cpp
        src/ui/swapchain.cpp)
    add_dependencies(p3fes p3fes_ui_shaders)
    if(P3FES_FAST_RELEASE)
        set_target_properties(p3fes_core p3fes_checks PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
        set_target_properties(p3fes p3fes-tool PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 0)
        set_target_properties(p3fes_imgui PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 3)
        set_target_properties(p3fes_rcheevos PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 5)
        # The shared runtime executes on every frame. Keep release optimization on for it and the hot guest code.
        foreach(target p3fes p3fes-tool p3fes_rcheevos p3fes_imgui)
            target_compile_options(${target} PRIVATE /clang:-O1)
        endforeach()
        # Keep line tables and profile feedback in the player and shared core.
        target_compile_options(p3fes_checks PRIVATE /clang:-O0)
        foreach(target p3fes-tool p3fes_checks p3fes_rcheevos p3fes_imgui)
            target_compile_options(${target} PRIVATE /clang:-g0 /clang:-fno-profile-instr-use)
        endforeach()
    else()
        target_precompile_headers(p3fes PRIVATE ${P3FES_HOST_HEADERS})
    endif()
    target_include_directories(p3fes PRIVATE ${P3FES_UI_SHADER_DIR} ${CMAKE_SOURCE_DIR}/third_party/sdl3/include
        ${CMAKE_SOURCE_DIR}/third_party/stb ${RC_DIR}/src)
    target_link_libraries(p3fes PRIVATE p3fes_core p3fes_imgui p3fes_rcheevos winhttp crypt32 shell32
        ${CMAKE_SOURCE_DIR}/third_party/sdl3/lib/SDL3.lib)
    target_compile_options(p3fes PRIVATE ${P3FES_WARNINGS})
    set_target_properties(p3fes PROPERTIES ENABLE_EXPORTS ON)
    if(P3FES_PACKAGE)
        target_compile_definitions(p3fes_core PUBLIC P3FES_PLAYER=1)
        target_sources(p3fes PRIVATE src/setup/install.cpp src/setup/window.cpp)
        # The vendored FFmpeg uses the Universal CRT provided by Windows 10 and 11.
        target_link_options(p3fes PRIVATE /NODEFAULTLIB:libucrt.lib /PDBALTPATH:%_PDB%)
        target_link_libraries(p3fes PRIVATE shell32 ucrt)
        set_target_properties(p3fes-tool PROPERTIES EXCLUDE_FROM_ALL ON)
    endif()
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # Start the release game without a console. Keep the same main(argc, argv) and the Debug console.
        if(CMAKE_BUILD_TYPE STREQUAL "Release")
            set_property(TARGET p3fes PROPERTY WIN32_EXECUTABLE TRUE)
            if(P3FES_PACKAGE)
                target_link_options(p3fes PRIVATE /ENTRY:wmainCRTStartup)
            else()
                target_link_options(p3fes PRIVATE /ENTRY:mainCRTStartup)
            endif()
        endif()
        target_link_options(p3fes PRIVATE /HIGHENTROPYVA:NO /STACK:67108864 /DEBUG /OPT:REF /OPT:NOICF /EXPORT:__chkstk /threads:3)
    endif()
    if(TARGET p3fes_guest)
        target_link_libraries(p3fes PRIVATE p3fes_guest)
        target_compile_definitions(p3fes PRIVATE P3FES_HAVE_GUEST=1)
    endif()
    # SDL3.dll next to p3fes.exe
    add_custom_command(TARGET p3fes POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/sdl3/bin/SDL3.dll $<TARGET_FILE_DIR:p3fes>/SDL3.dll
        VERBATIM)
    # The project icon (resources/p3fes.svg is its source): the executable's first icon, which SDL also gives the
    # window and the taskbar.
    enable_language(RC)
    target_sources(p3fes PRIVATE resources/p3fes.rc)
    # The resource compiler's dependency scan misses the files named inside the script.
    set_property(SOURCE resources/p3fes.rc APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_SOURCE_DIR}/resources/p3fes.ico" "${CMAKE_SOURCE_DIR}/resources/achievement-unlock.wav")
    if(P3FES_PACKAGE)
        include(src/setup/package.cmake)
    endif()
endif()
