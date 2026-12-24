cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PS2InputManagerTests LANGUAGES CXX)
    include(CTest)
endif()

get_filename_component(PS2_INPUT_DEFAULT_RUNTIME_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ps2xRuntime" ABSOLUTE)
set(PS2_INPUT_RUNTIME_DIR "${PS2_INPUT_DEFAULT_RUNTIME_DIR}" CACHE PATH "Runtime source to test")

# Only the raylib-free core of the input manager is compiled here.
add_executable(ps2_input_manager_tests
    input_manager_tests.cpp
    "${PS2_INPUT_RUNTIME_DIR}/src/lib/input_manager.cpp"
)
target_include_directories(ps2_input_manager_tests PRIVATE "${PS2_INPUT_RUNTIME_DIR}/include")
target_compile_features(ps2_input_manager_tests PRIVATE cxx_std_20)

foreach(test_name IN ITEMS merge_buttons_or merge_axis_larger_magnitude merge_raw_passthrough
        pad_significance mouse_to_stick mouse_accumulator mouse_look tracker_switch tracker_hysteresis
        tracker_no_flap_when_both_active pad_selector_slots pad_selector_stuck_device pad_selector_held_input_keeps_pad
        two_player_slots two_player_second_controller_joins two_player_controller_lost_and_back
        two_player_idle_virtual_controller two_player_off_and_on)
    add_test(NAME "input.${test_name}" COMMAND ps2_input_manager_tests "${test_name}")
    set_tests_properties("input.${test_name}" PROPERTIES LABELS "input" TIMEOUT 30)
endforeach()

# GTA SA PC-default key mapping (raylib-free).
add_executable(ps2_pc_keymap_tests
    pc_keymap_tests.cpp
    "${PS2_INPUT_RUNTIME_DIR}/src/lib/pc_keymap.cpp"
)
target_include_directories(ps2_pc_keymap_tests PRIVATE "${PS2_INPUT_RUNTIME_DIR}/include")
target_compile_features(ps2_pc_keymap_tests PRIVATE cxx_std_20)

foreach(test_name IN ITEMS onfoot_buttons onfoot_sticks walk_modifier vehicle_buttons menu_keys unknown_is_onfoot
        wheel_pulse_onfoot wheel_zoom_and_vehicle wheel_queue_cap tables_sane)
    add_test(NAME "pckeys.${test_name}" COMMAND ps2_pc_keymap_tests "${test_name}")
    set_tests_properties("pckeys.${test_name}" PROPERTIES LABELS "input" TIMEOUT 30)
endforeach()