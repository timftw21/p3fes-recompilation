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

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl
    add_compile_options(/utf-8 /clang:-march=x86-64-v3)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    set(P3FES_WARNINGS /W4)
else()
    add_compile_options(-march=x86-64-v3)
    set(P3FES_WARNINGS -Wall -Wextra)
endif()

# Shared core: everything both executables use.
add_library(p3fes_core STATIC
    src/common/bytes.cpp
    src/common/cpu.cpp
    src/common/file.cpp
    src/common/json.cpp
    src/common/json_read.cpp
    src/common/sha256.cpp
    src/cpu/arena.cpp
    src/cpu/fault.cpp
    src/cpu/ps2float.cpp
    src/cpu/runtime.cpp
    src/cpu/selftest.cpp
    src/cpu/stop.cpp
    src/cpu/vu0.cpp
    src/install/assets.cpp
    src/install/disc.cpp
    src/install/install.cpp
    src/install/iop.cpp
    src/install/iso9660.cpp
    src/recompiler/census.cpp
    src/recompiler/ee_analysis.cpp
    src/recompiler/elf.cpp
    src/recompiler/emit_function.cpp
    src/recompiler/emit_insn.cpp
    src/recompiler/emit_program.cpp
    src/recompiler/emit_state.cpp
    src/recompiler/emit_tests.cpp
    src/recompiler/flags.cpp
    src/recompiler/ps2_tables.cpp
    src/recompiler/r5900.cpp
    src/recompiler/recompile.cpp
    src/recompiler/vu.cpp
)
target_include_directories(p3fes_core PUBLIC src)
target_compile_options(p3fes_core PRIVATE ${P3FES_WARNINGS})

add_executable(p3fes-tool
    src/tool.cpp
    src/diagnostics/cpu_bench.cpp
    src/diagnostics/cpu_command.cpp
    src/diagnostics/cpu_model.cpp
    src/diagnostics/cpu_r5900_reference.cpp
    src/diagnostics/cpu_unicorn.cpp
    src/diagnostics/mmi_reference.cpp
    src/diagnostics/run.cpp
    src/diagnostics/unicorn_oracle.cpp
)
target_link_libraries(p3fes-tool PRIVATE p3fes_core)
target_compile_options(p3fes-tool PRIVATE ${P3FES_WARNINGS})
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # The guest window sits at 16 TiB (src/cpu/layout.h). Without high-entropy ASLR Windows keeps images, heaps
    # and stacks in the lowest 8 TiB, so the window's base stays free. Translated functions call each other with
    # native calls, so a run needs a deep stack (reserved, not committed).
    target_link_options(p3fes-tool PRIVATE /HIGHENTROPYVA:NO /STACK:67108864)
endif()

# The guest library: the C++ that `p3fes-tool recompile --stage all` writes into data/local/generated. Without
# it everything above still builds, which is how the generator is bootstrapped.
set(P3FES_GENERATED_DIR ${CMAKE_SOURCE_DIR}/data/local/generated)
if(EXISTS ${P3FES_GENERATED_DIR}/sources.cmake)
    include(${P3FES_GENERATED_DIR}/sources.cmake)  # P3FES_GUEST_SOURCES
    add_library(p3fes_guest STATIC ${P3FES_GUEST_SOURCES})
    target_include_directories(p3fes_guest PUBLIC ${P3FES_GENERATED_DIR})
    target_link_libraries(p3fes_guest PUBLIC p3fes_core)
    target_precompile_headers(p3fes_guest PRIVATE ${CMAKE_SOURCE_DIR}/src/cpu/guest.h)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # Wrapping signed arithmetic, aliasing through the guest window and no fused multiply-add are part of what
        # the generated code means (DESIGN.txt section 2); the float helpers are exact integer code regardless.
        target_compile_options(p3fes_guest PRIVATE ${P3FES_WARNINGS} /O2 /clang:-fwrapv /clang:-fno-strict-aliasing
                               /clang:-ffp-contract=off)
    else()
        target_compile_options(p3fes_guest PRIVATE ${P3FES_WARNINGS} -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off)
    endif()
    target_link_libraries(p3fes-tool PRIVATE p3fes_guest)
    target_compile_definitions(p3fes-tool PRIVATE P3FES_HAVE_GUEST=1)
endif()

# The generated CPU check functions (`p3fes-tool recompile --stage tests`): one function per instruction form in
# reached code and per branch group, built into p3fes-tool only.
set(P3FES_TESTS_DIR ${CMAKE_SOURCE_DIR}/data/local/generated_tests)
if(EXISTS ${P3FES_TESTS_DIR}/sources.cmake)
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
    target_link_libraries(p3fes-tool PRIVATE p3fes_tests)
    target_compile_definitions(p3fes-tool PRIVATE P3FES_HAVE_TESTS=1)
endif()
