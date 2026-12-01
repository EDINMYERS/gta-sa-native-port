cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PS2PadVibrationTests LANGUAGES CXX)
    include(CTest)
endif()

get_filename_component(PS2_PADVIB_DEFAULT_RUNTIME_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ps2xRuntime" ABSOLUTE)
set(PS2_PADVIB_RUNTIME_DIR "${PS2_PADVIB_DEFAULT_RUNTIME_DIR}" CACHE PATH "Runtime source to test")

# Header-only actuator decoding used by Kernel/Stubs/Pad.cpp (no raylib, no runtime).
add_executable(ps2_padvib_tests padvib_tests.cpp)
target_include_directories(ps2_padvib_tests PRIVATE "${PS2_PADVIB_RUNTIME_DIR}/src/lib/Kernel/Stubs")
target_compile_features(ps2_padvib_tests PRIVATE cxx_std_20)

foreach(test_name IN ITEMS default_align custom_align zeros_stop small_binary large_threshold
        none_bytes_ignored large_passthrough)
    add_test(NAME "padvib.${test_name}" COMMAND ps2_padvib_tests "${test_name}")
    set_tests_properties("padvib.${test_name}" PROPERTIES LABELS "padvib" TIMEOUT 30)
endforeach()
