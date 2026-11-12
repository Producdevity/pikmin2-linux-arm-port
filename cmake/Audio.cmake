# Audio: the DSP running JAudio's microcode on the CPU, beside Starlet's audio interface
# (starlet::ai) and ARAM (starlet::ar). The game links it with pikmin2_platform.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()
get_filename_component(p2_audio_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
find_package(Threads REQUIRED)
add_library(pikmin2_audio STATIC
    "${p2_audio_root}/src/platform/audio_dsp.cpp"
    "${p2_audio_root}/src/platform/audio_wave.cpp")
target_include_directories(pikmin2_audio PUBLIC "${p2_audio_root}/src")
target_link_libraries(pikmin2_audio PUBLIC pikmin2_headers starlet::os starlet::ai starlet::ar Threads::Threads)
target_compile_options(pikmin2_audio PRIVATE -ffunction-sections -fdata-sections)

if(BUILD_TESTING)
    add_executable(pikmin2_audio_tests "${p2_audio_root}/tests/platform/audio_tests.cpp")
    target_link_libraries(pikmin2_audio_tests PRIVATE pikmin2_audio)
    add_test(NAME pikmin2_audio COMMAND pikmin2_audio_tests)
    set_tests_properties(pikmin2_audio PROPERTIES TIMEOUT 30)
endif()
