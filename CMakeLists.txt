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
    src/install/assets.cpp
    src/install/disc.cpp
    src/install/install.cpp
    src/install/iop.cpp
    src/install/iso9660.cpp
    src/recompiler/census.cpp
    src/recompiler/ee_analysis.cpp
    src/recompiler/elf.cpp
    src/recompiler/ps2_tables.cpp
    src/recompiler/r5900.cpp
    src/recompiler/vu.cpp
)
target_include_directories(p3fes_core PUBLIC src)
target_compile_options(p3fes_core PRIVATE ${P3FES_WARNINGS})

add_executable(p3fes-tool src/tool.cpp)
target_link_libraries(p3fes-tool PRIVATE p3fes_core)
target_compile_options(p3fes-tool PRIVATE ${P3FES_WARNINGS})
