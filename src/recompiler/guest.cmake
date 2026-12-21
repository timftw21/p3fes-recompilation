# The reference runs include particle-heavy battles that local training may
# never enter. Keep their hot loops optimized alongside locally measured ones.
function(p3fes_guest_profile output)
    set(reference "${CMAKE_SOURCE_DIR}/knowledge/guest_hot.tsv")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${reference}")
    file(STRINGS "${reference}" hot REGEX "^0x")
    list(TRANSFORM hot REPLACE "^0x([0-9a-f]+).*" "f_\\1")
    if(P3FES_PGO_MODE STREQUAL "USE")
        # The maximum counter includes loops inside rarely called functions.
        find_program(P3FES_PROFDATA llvm-profdata HINTS "${compiler_bin}" REQUIRED)
        execute_process(
            COMMAND "${P3FES_PROFDATA}" show --function=@guest@@ --value-cutoff=10000 "${P3FES_PGO_PROFILE}"
            OUTPUT_VARIABLE counters COMMAND_ERROR_IS_FATAL ANY)
        string(REGEX MATCHALL "f_[0-9a-f]+@guest@@" trained "${counters}")
        list(TRANSFORM trained REPLACE "@guest@@" "")
        list(APPEND hot ${trained})
        list(REMOVE_DUPLICATES hot)
    endif()
    if(NOT hot)
        message(WARNING "No frequently executed guest functions in the profile. Optimizing the entire guest.")
        return()
    endif()
    list(LENGTH hot count)
    message(STATUS "p3fes: optimizing ${count} frequently executed guest functions")
    list(TRANSFORM hot PREPEND "#define P3FES_HOT_")
    list(JOIN hot "\n" definitions)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/guest_profile.h")
    file(CONFIGURE OUTPUT "${header}" CONTENT "${definitions}\n" @ONLY)
    set(${output} "${header}" PARENT_SCOPE)
endfunction()

function(p3fes_guest_target target)
    target_include_directories(${target} PUBLIC ${P3FES_GENERATED_DIR})
    target_link_libraries(${target} PUBLIC p3fes_core)
    target_precompile_headers(${target} PRIVATE ${CMAKE_SOURCE_DIR}/src/cpu/guest.h
                               ${P3FES_GENERATED_DIR}/functions.h ${guest_profile})
    # Wrapping signed arithmetic, aliasing through the guest window and no fused multiply-add
    # are part of what the generated code means (DESIGN.txt section 2).
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE ${P3FES_WARNINGS} /clang:-fwrapv
                               /clang:-fno-strict-aliasing /clang:-ffp-contract=off)
        if(NOT guest_profile)
            target_compile_options(${target} PRIVATE /O2)
        endif()
    else()
        target_compile_options(${target} PRIVATE ${P3FES_WARNINGS} -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off)
    endif()
endfunction()

# Old manifests lack selection guards and still compile in one pass.
if(P3FES_FAST_RELEASE AND P3FES_GUEST_SHARDS)
    p3fes_guest_profile(guest_profile)
endif()
add_library(p3fes_guest STATIC ${P3FES_GUEST_SOURCES})
p3fes_guest_target(p3fes_guest)
if(guest_profile)
    # Build the same address-ordered sources in complementary batches. Only the
    # selected functions go through the optimizer. The table references both sets.
    add_library(p3fes_guest_hot OBJECT ${P3FES_GUEST_SHARDS})
    p3fes_guest_target(p3fes_guest_hot)
    target_compile_definitions(p3fes_guest_hot PRIVATE P3FES_COMPILE_HOT)
    target_compile_options(p3fes_guest_hot PRIVATE /clang:-O1)
    target_sources(p3fes_guest PRIVATE $<TARGET_OBJECTS:p3fes_guest_hot>)
    set_target_properties(p3fes_guest_hot PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 20)
    set_target_properties(p3fes_guest PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 12)
    # Even at -O0 Clang normally inlines all the always_inline CPU helpers. Keep
    # them as direct native calls in infrequently executed functions instead.
    target_compile_options(p3fes_guest PRIVATE /clang:-O0 /clang:-g0 /clang:-fno-profile-instr-use
                           /clang:-Xclang /clang:-disable-llvm-passes)
endif()
