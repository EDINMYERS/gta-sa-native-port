# Native build of GTA San Andreas (SLUS-20946, v3.00) from PS2Recomp output.
# Reuses the PS2Recomp checkout as a subproject and the already-downloaded
# raylib / imgui / rlImGui sources (FetchContent is forced offline).
cmake_minimum_required(VERSION 3.21)
project(gta_sa_native C CXX)

set(PS2RECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../RESEARCH/Tools/PS2Recomp" CACHE PATH "PS2Recomp checkout")
set(GTA_MAIN_GEN "${CMAKE_CURRENT_SOURCE_DIR}/../../Recompiled/main-ovl-stubs_2026-11-28" CACHE PATH "main recompile output")
set(GTA_OVL_GEN "${CMAKE_CURRENT_SOURCE_DIR}/../../Recompiled/overlays-v2_2026-11-28" CACHE PATH "overlay recompile outputs")
set(GTA_UNITY_BATCH 64 CACHE STRING "unity build batch size for generated code")

# Offline when sources fetched earlier exist in out/build-rt/_deps (the dev PC); otherwise (a fresh checkout,
# the release builder) FetchContent downloads raylib, imgui and rlImGui at the tags ps2xRuntime pins.
if(EXISTS "${PS2RECOMP_ROOT}/out/build-rt/_deps/raylib-src/CMakeLists.txt")
    set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_RAYLIB  "${PS2RECOMP_ROOT}/out/build-rt/_deps/raylib-src"  CACHE PATH "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_IMGUI   "${PS2RECOMP_ROOT}/out/build-rt/_deps/imgui-src"   CACHE PATH "" FORCE)
    set(FETCHCONTENT_SOURCE_DIR_RLIMGUI "${PS2RECOMP_ROOT}/out/build-rt/_deps/rlimgui-src" CACHE PATH "" FORCE)
endif()

set(PS2X_BUILD_RECOMP OFF CACHE BOOL "" FORCE)
set(PS2X_BUILD_RUNTIME ON CACHE BOOL "" FORCE)
set(PS2X_BUILD_ANALYZER OFF CACHE BOOL "" FORCE)
set(PS2X_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(PS2X_BUILD_STUDIO OFF CACHE BOOL "" FORCE)
set(PS2X_ENABLE_FFMPEG OFF CACHE BOOL "" FORCE)
set(PS2X_ENABLE_SCCACHE OFF CACHE BOOL "" FORCE)

# 12-16: AVX2 code when the build PC has it. Tools/builder/Build-FromIso.ps1 detects the CPU and passes GTA_AVX2;
# a PC without AVX2 (older or low-end) gets the SSE2 build, which runs everywhere. Results stay the same: under
# /fp:precise MSVC neither contracts to FMA (VS 2022 17.0+) nor reassociates.
option(GTA_AVX2 "Compile for CPUs with AVX2 (most PCs since 2013-2017)" OFF)
# The PS2X_TRACE_CALLS call tracer costs an enter and exit hook in every generated function: developer builds only.
option(GTA_CALL_TRACE "Compile the PS2X_TRACE_CALLS call tracer into generated code" OFF)
if(MSVC AND GTA_AVX2)
    add_compile_options(/arch:AVX2)
endif()
if(GTA_CALL_TRACE)
    add_compile_definitions(PS2X_CALL_TRACE=1)
endif()

add_subdirectory("${PS2RECOMP_ROOT}" ps2recomp EXCLUDE_FROM_ALL)

file(GLOB GTA_MAIN_SOURCES CONFIGURE_DEPENDS "${GTA_MAIN_GEN}/*.cpp")
# Each overlay is its own OBJECT library: its folder comes first on the include path so the
# generated <ps2_recompiled_functions.h>/<ps2_recompiled_stubs.h> resolve to that overlay's own
# headers; unity batches + its own PCH keep it fast. Overlay changes never touch the main target.
set(GTA_OVL_TARGETS "")
set(N_OVL 0)
foreach(OVL IN ITEMS MPEG CREDITS INIT CLOTHES JPEG FILELOAD MC CUTSCENE)
    file(GLOB OVL_SRC CONFIGURE_DEPENDS "${GTA_OVL_GEN}/${OVL}/*.cpp")
    list(FILTER OVL_SRC EXCLUDE REGEX "register_functions\\.cpp$")   # replaced by generated/overlay_tables.cpp
    list(LENGTH OVL_SRC N_THIS)
    math(EXPR N_OVL "${N_OVL} + ${N_THIS}")
    set(T "gta_ovl_${OVL}")
    add_library(${T} OBJECT ${OVL_SRC})
    target_include_directories(${T} BEFORE PRIVATE "${GTA_OVL_GEN}/${OVL}")
    target_link_libraries(${T} PRIVATE ps2_runtime)
    if(MSVC)
        target_compile_options(${T} PRIVATE /FS /bigobj /MP)
    endif()
    set_target_properties(${T} PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE ${GTA_UNITY_BATCH})
    target_precompile_headers(${T} PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
        "${GTA_OVL_GEN}/${OVL}/ps2_recompiled_functions.h"
        "${GTA_OVL_GEN}/${OVL}/ps2_recompiled_stubs.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h")
    list(APPEND GTA_OVL_TARGETS ${T})
endforeach()
# MAINX: main-ELF functions missing from the main build (pointer-only/leaf functions), recompiled
# separately with MAINX_ names; registered into empty main-table slots by the GTA override.
set(GTA_MAINX_GEN "${CMAKE_CURRENT_SOURCE_DIR}/../../Recompiled/mainx_2026-11-28" CACHE PATH "MAINX recompile output")
file(GLOB MAINX_SRC CONFIGURE_DEPENDS "${GTA_MAINX_GEN}/*.cpp")
list(FILTER MAINX_SRC EXCLUDE REGEX "register_functions\\.cpp$")
if(MAINX_SRC)
    add_library(gta_mainx OBJECT ${MAINX_SRC})
    target_include_directories(gta_mainx BEFORE PRIVATE "${GTA_MAINX_GEN}")
    target_link_libraries(gta_mainx PRIVATE ps2_runtime)
    if(MSVC)
        target_compile_options(gta_mainx PRIVATE /FS /bigobj /MP)
    endif()
    set_target_properties(gta_mainx PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE ${GTA_UNITY_BATCH})
    target_precompile_headers(gta_mainx PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
        "${GTA_MAINX_GEN}/ps2_recompiled_functions.h"
        "${GTA_MAINX_GEN}/ps2_recompiled_stubs.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h")
    list(APPEND GTA_OVL_TARGETS gta_mainx)
endif()
list(LENGTH GTA_MAIN_SOURCES N_MAIN)
message(STATUS "gta_sa_native: ${N_MAIN} main + ${N_OVL} overlay generated sources")

add_executable(gta_sa_native
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/main.cpp"
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/ps2_debug_panel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlay_tables.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/gta_sa_override.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gta_sa_sampler.cpp"
    ${GTA_MAIN_SOURCES}
)
target_include_directories(gta_sa_native BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/generated/include")
target_link_libraries(gta_sa_native PRIVATE ps2_runtime rlImGui imgui ${GTA_OVL_TARGETS})
option(GTA_TEST_HOOKS "Compile the story-test driver (autopilot, status file) into gta_sa_native" ON)
target_compile_definitions(gta_sa_native PRIVATE PS2X_ENABLE_DEBUG_UI=1)
if(NOT GTA_TEST_HOOKS)
    target_compile_definitions(gta_sa_native PRIVATE GTA_TEST_HOOKS=0)
endif()
if(MSVC)
    target_compile_options(gta_sa_native PRIVATE /FS /bigobj /MP)
    # Linker map: lets Tools\Resolve-SamplerRvas.ps1 name runtime functions from PS2X_EE_SAMPLER output.
    target_link_options(gta_sa_native PRIVATE "/MAP:$<TARGET_FILE_DIR:gta_sa_native>/gta_sa_native.map")
endif()
set_target_properties(gta_sa_native PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE ${GTA_UNITY_BATCH})
# Hand-written sources stay out of unity batches.
set_source_files_properties(
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/main.cpp"
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/ps2_debug_panel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlay_tables.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/gta_sa_override.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gta_sa_sampler.cpp"
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON SKIP_PRECOMPILE_HEADERS ON)
target_precompile_headers(gta_sa_native PRIVATE
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/include/ps2_recompiled_functions.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/include/ps2_recompiled_stubs.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h"
)
