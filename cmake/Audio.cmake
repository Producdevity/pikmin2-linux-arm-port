# Audio: the AI DMA, the DSP running JAudio's microcode on the CPU, and, on the
# handheld, the SDL output. The game links it with pikmin2_platform.
get_filename_component(p2_audio_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
find_package(Threads REQUIRED)
add_library(pikmin2_audio STATIC
    "${p2_audio_root}/src/platform/audio_ai.cpp"
    "${p2_audio_root}/src/platform/audio_dsp.cpp"
    "${p2_audio_root}/src/platform/audio_wave.cpp")
target_include_directories(pikmin2_audio PUBLIC "${p2_audio_root}/src")
target_link_libraries(pikmin2_audio PUBLIC pikmin2_headers Threads::Threads)
target_compile_options(pikmin2_audio PRIVATE -ffunction-sections -fdata-sections)
if(P2_GLES AND NOT APPLE)
    find_path(P2_SDL_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2 REQUIRED)
    find_library(P2_SDL_LIBRARY SDL2 REQUIRED)
    target_sources(pikmin2_audio PRIVATE "${p2_audio_root}/src/platform/sdl_audio_output.cpp")
    target_include_directories(pikmin2_audio PRIVATE "${P2_SDL_INCLUDE_DIR}")
    target_link_libraries(pikmin2_audio PUBLIC "${P2_SDL_LIBRARY}")
endif()

if(BUILD_TESTING)
    add_executable(pikmin2_audio_tests "${p2_audio_root}/tests/platform/audio_tests.cpp")
    target_link_libraries(pikmin2_audio_tests PRIVATE pikmin2_audio pikmin2_guest_os)
    add_test(NAME pikmin2_audio COMMAND pikmin2_audio_tests)
    set_tests_properties(pikmin2_audio PROPERTIES TIMEOUT 30)
endif()
