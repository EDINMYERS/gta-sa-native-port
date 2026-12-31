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
option(GTA_NO_STACK_CHECKS "Compile without MSVC stack-cookie checks (/GS-); changing it recompiles everything" ON)
if(MSVC AND GTA_NO_STACK_CHECKS)
    # No stack-cookie checks: they were 5.8% of the runtime samples, and MSVC adds them to generated functions with
    # local arrays. PS2Recomp's own release build uses /GS- too (ReleaseMode.cmake), but that is not used here.
    add_compile_options(/GS-)
endif()
if(GTA_CALL_TRACE)
    add_compile_definitions(PS2X_CALL_TRACE=1)
endif()

add_subdirectory("${PS2RECOMP_ROOT}" ps2recomp EXCLUDE_FROM_ALL)

# The setup compiles the runtime (ps2_runtime, rlImGui) while the disc is still being copied and translated: with this on, the
# sources made from the disc are not looked for. The next configure without it goes on in the same folder.
option(GTA_RUNTIME_ONLY "Only the targets that need nothing from the disc" OFF)
if(GTA_RUNTIME_ONLY)
    return()
endif()

# Functions that work in the scratchpad all the time (collision, matrices for VU1). The files with them include
# scratchpad_direct.h first, which gives them a short way there.
set(GTA_SCRATCHPAD_CODE 103080 105ba0 10fbf0 10fc70 11f080 1205d0 123770 1239e0 3229e0 34ea08 34f288 363ed8 367658 368a68 4cef00
    500310 5073c0)
list(JOIN GTA_SCRATCHPAD_CODE "|" GTA_SCRATCHPAD_REGEX)
set(GTA_SCRATCHPAD_INCLUDE "#include \"${CMAKE_CURRENT_SOURCE_DIR}/scratchpad_direct.h\"\n")

# Batches the generated sources into files that #include GTA_UNITY_BATCH of them each, and returns those instead.
# CMake's own UNITY_BUILD does the same, but its generate step then takes many minutes on the ~98k main sources;
# with ready-made batches CMake sees about 1,700 files and generates in seconds. A batch is rewritten only when its
# content changes, and leftover batches are removed. After adding or removing generated files, re-run CMake (there is
# no glob check on every build; port\Build-Port.ps1 always runs the configure step).
function(gta_unity_batches OUT_VAR NAME)
    set(BATCHES "")
    set(TEXT "")
    set(N 0)
    set(INDEX 0)
    foreach(SRC IN LISTS ARGN)
        string(APPEND TEXT "#include \"${SRC}\"\n")
        math(EXPR N "${N} + 1")
        if(N EQUAL GTA_UNITY_BATCH)
            set(BATCH "${CMAKE_CURRENT_BINARY_DIR}/unity/${NAME}/${NAME}_${INDEX}.cpp")
            if(TEXT MATCHES "_0x(${GTA_SCRATCHPAD_REGEX})\\.cpp")
                string(PREPEND TEXT "${GTA_SCRATCHPAD_INCLUDE}")
            endif()
            file(CONFIGURE OUTPUT "${BATCH}" CONTENT "${TEXT}" @ONLY)
            list(APPEND BATCHES "${BATCH}")
            math(EXPR INDEX "${INDEX} + 1")
            set(TEXT "")
            set(N 0)
        endif()
    endforeach()
    if(N GREATER 0)
        set(BATCH "${CMAKE_CURRENT_BINARY_DIR}/unity/${NAME}/${NAME}_${INDEX}.cpp")
        if(TEXT MATCHES "_0x(${GTA_SCRATCHPAD_REGEX})\\.cpp")
            string(PREPEND TEXT "${GTA_SCRATCHPAD_INCLUDE}")
        endif()
        file(CONFIGURE OUTPUT "${BATCH}" CONTENT "${TEXT}" @ONLY)
        list(APPEND BATCHES "${BATCH}")
    endif()
    # Batches left from an earlier run with more files would still #include deleted sources: remove them.
    file(GLOB OLD_BATCHES "${CMAKE_CURRENT_BINARY_DIR}/unity/${NAME}/*.cpp")
    if(BATCHES)
        list(REMOVE_ITEM OLD_BATCHES ${BATCHES})
    endif()
    if(OLD_BATCHES)
        file(REMOVE ${OLD_BATCHES})
    endif()
    set(${OUT_VAR} "${BATCHES}" PARENT_SCOPE)
endfunction()

# The translator can write batches itself (batch_guest_kb in Builds/config/*.toml.in). Each of its batch_<address>.cpp files is
# compiled through a small file of the same name here, which keeps the paths of the objects short. The slowest ones come first:
# ninja starts them in this order, so that none of them is still running alone at the end. How slow they are is known, because
# every player has the same disc (compile_costs.txt: part, tenths of a second, MB of memory); the size stands in for unknown ones.
set(GTA_COSTS "${CMAKE_CURRENT_SOURCE_DIR}/compile_costs.txt")
if(EXISTS "${GTA_COSTS}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GTA_COSTS}")
    file(STRINGS "${GTA_COSTS}" GTA_COST_LINES REGEX "^[^#]")
    foreach(LINE IN LISTS GTA_COST_LINES)
        if(LINE MATCHES "^([^ ]+) ([0-9]+) ")
            set("GTA_COST_${CMAKE_MATCH_1}" ${CMAKE_MATCH_2})
        endif()
    endforeach()
endif()
function(gta_ready_batches OUT_VAR NAME)
    # A ready batch has its first function in its name and goes up to the next one.
    set(DIRECT "")
    if(NAME STREQUAL "main")
        foreach(CODE IN LISTS GTA_SCRATCHPAD_CODE)
            set(OWNER "")
            foreach(SRC IN LISTS ARGN)
                get_filename_component(STEM "${SRC}" NAME)
                if(STEM MATCHES "^batch_" AND STEM STRLESS "batch_00${CODE}.cpq" AND STEM STRGREATER "${OWNER}")
                    set(OWNER "${STEM}")
                endif()
            endforeach()
            list(APPEND DIRECT "${OWNER}")
        endforeach()
    endif()
    set(BY_COST "")
    foreach(SRC IN LISTS ARGN)
        get_filename_component(STEM "${SRC}" NAME_WE)
        if(DEFINED "GTA_COST_${NAME}/${STEM}")
            set(COST "${GTA_COST_${NAME}/${STEM}}")
        else()
            file(SIZE "${SRC}" BYTES)
            math(EXPR COST "${BYTES} / 60000")
        endif()
        list(APPEND BY_COST "${COST}|${SRC}")
    endforeach()
    list(SORT BY_COST COMPARE NATURAL ORDER DESCENDING)
    set(BATCHES "")
    foreach(ITEM IN LISTS BY_COST)
        string(REGEX REPLACE "^[0-9]+\\|" "" SRC "${ITEM}")
        get_filename_component(STEM "${SRC}" NAME)
        set(BATCH "${CMAKE_CURRENT_BINARY_DIR}/unity/${NAME}/${STEM}")
        set(TEXT "#include \"${SRC}\"\n")
        if(STEM IN_LIST DIRECT)
            string(PREPEND TEXT "${GTA_SCRATCHPAD_INCLUDE}")
        endif()
        file(CONFIGURE OUTPUT "${BATCH}" CONTENT "${TEXT}" @ONLY)
        list(APPEND BATCHES "${BATCH}")
    endforeach()
    file(GLOB OLD_BATCHES "${CMAKE_CURRENT_BINARY_DIR}/unity/${NAME}/*.cpp")
    list(REMOVE_ITEM OLD_BATCHES ${BATCHES})
    if(OLD_BATCHES)
        file(REMOVE ${OLD_BATCHES})
    endif()
    set(${OUT_VAR} "${BATCHES}" PARENT_SCOPE)
endfunction()

# The generated sources of one folder, in batches either way. register_functions.cpp of the overlays and MAINX is left out:
# generated/overlay_tables.cpp takes its place.
function(gta_generated_sources OUT_VAR OUT_COUNT NAME DIR)
    file(GLOB READY "${DIR}/batch_*.cpp")
    if(READY)
        set(SOURCES ${READY})
        if(NAME STREQUAL "main")
            list(APPEND SOURCES "${DIR}/register_functions.cpp")
        endif()
        list(LENGTH SOURCES COUNT)
        gta_ready_batches(BATCHES ${NAME} ${SOURCES})
    else()
        file(GLOB SOURCES "${DIR}/*.cpp")
        if(NOT NAME STREQUAL "main")
            list(FILTER SOURCES EXCLUDE REGEX "register_functions\\.cpp$")
        endif()
        list(LENGTH SOURCES COUNT)
        gta_unity_batches(BATCHES ${NAME} ${SOURCES})
    endif()
    set(${OUT_VAR} "${BATCHES}" PARENT_SCOPE)
    set(${OUT_COUNT} "${COUNT}" PARENT_SCOPE)
endfunction()

gta_generated_sources(GTA_MAIN_SOURCES N_MAIN main "${GTA_MAIN_GEN}")
# Each overlay is its own OBJECT library: its folder comes first on the include path so the
# generated <ps2_recompiled_functions.h>/<ps2_recompiled_stubs.h> resolve to that overlay's own
# headers; unity batches + its own PCH keep it fast. Overlay changes never touch the main target.
set(GTA_OVL_TARGETS "")
set(N_OVL 0)
foreach(OVL IN ITEMS MPEG CREDITS INIT CLOTHES JPEG FILELOAD MC CUTSCENE)
    set(T "gta_ovl_${OVL}")
    gta_generated_sources(OVL_SRC N_THIS ${T} "${GTA_OVL_GEN}/${OVL}")
    math(EXPR N_OVL "${N_OVL} + ${N_THIS}")
    add_library(${T} OBJECT ${OVL_SRC})
    target_include_directories(${T} BEFORE PRIVATE "${GTA_OVL_GEN}/${OVL}")
    target_link_libraries(${T} PRIVATE ps2_runtime)
    if(MSVC)
        target_compile_options(${T} PRIVATE /FS /bigobj /MP)
    endif()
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
gta_generated_sources(MAINX_SRC N_MAINX gta_mainx "${GTA_MAINX_GEN}")
if(MAINX_SRC)
    add_library(gta_mainx OBJECT ${MAINX_SRC})
    target_include_directories(gta_mainx BEFORE PRIVATE "${GTA_MAINX_GEN}")
    target_link_libraries(gta_mainx PRIVATE ps2_runtime)
    if(MSVC)
        target_compile_options(gta_mainx PRIVATE /FS /bigobj /MP)
    endif()
    target_precompile_headers(gta_mainx PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
        "${GTA_MAINX_GEN}/ps2_recompiled_functions.h"
        "${GTA_MAINX_GEN}/ps2_recompiled_stubs.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h")
    list(APPEND GTA_OVL_TARGETS gta_mainx)
endif()
message(STATUS "gta_sa_native: ${N_MAIN} main + ${N_OVL} overlay generated source files")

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
    # The functions that profiles saw running are linked side by side; they lay all over 150 MB of code, on a page each.
    # The linker skips names that no longer exist. Only the link step changes, nothing is compiled again.
    set(GTA_ORDER_FILE "${CMAKE_CURRENT_SOURCE_DIR}/hot_functions.txt")
    option(GTA_ORDER "Link the often used functions side by side (hot_functions.txt)" ON)
    if(GTA_ORDER AND EXISTS "${GTA_ORDER_FILE}")
        target_link_options(gta_sa_native PRIVATE "/ORDER:@${GTA_ORDER_FILE}")
        set_property(TARGET gta_sa_native APPEND PROPERTY LINK_DEPENDS "${GTA_ORDER_FILE}")
    endif()
    # UTF-8 as the program's code page: names in any alphabet work. Link step only, nothing is compiled again.
    target_sources(gta_sa_native PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/utf8.manifest")
endif()
# Hand-written sources stay out of the unity batches and do not use the precompiled header.
set_source_files_properties(
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/main.cpp"
    "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/ps2_debug_panel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlay_tables.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/gta_sa_override.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gta_sa_sampler.cpp"
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
target_precompile_headers(gta_sa_native PRIVATE
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/include/ps2_recompiled_functions.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/include/ps2_recompiled_stubs.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
    "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h"
)
