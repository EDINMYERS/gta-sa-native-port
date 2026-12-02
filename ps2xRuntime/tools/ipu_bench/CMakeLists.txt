cmake_minimum_required(VERSION 3.20)

# Standalone host benchmark for the IPU emulation: decodes the MPEG-2 video of a .PSS movie
# through Ps2Ipu the way libmpeg drives it (FDEC/VDEC/BDEC per macroblock, CSC per picture).
#   cmake -S ps2xRuntime/tools/ipu_bench -B out/ipu_bench && cmake --build out/ipu_bench --config Release
project(ps2_ipu_bench LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PS2X_RUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
# Point at another ps2_ipu.cpp (e.g. an older revision) to A/B the same movie.
set(PS2X_IPU_SOURCE "${PS2X_RUNTIME_DIR}/src/lib/ps2_ipu.cpp" CACHE FILEPATH "Ps2Ipu implementation to benchmark")

add_executable(ps2_ipu_bench
    ipu_bench.cpp
    ${PS2X_IPU_SOURCE}
)
target_include_directories(ps2_ipu_bench PRIVATE ${PS2X_RUNTIME_DIR}/include)
if(MSVC)
    target_compile_options(ps2_ipu_bench PRIVATE /O2 /W3)
endif()
