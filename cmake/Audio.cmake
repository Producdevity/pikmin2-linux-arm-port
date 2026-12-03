# Audio: Starlet's model of the game's DSP microcode (starlet::dsp) behind the SDK's DSP calls,
# beside Starlet's audio interface (starlet::ai) and ARAM (starlet::ar). The game links it with
# pikmin2_platform.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()
get_filename_component(p2_audio_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
add_library(pikmin2_audio STATIC "${p2_audio_root}/src/platform/audio_dsp.cpp")
target_include_directories(pikmin2_audio PUBLIC "${p2_audio_root}/src")
target_link_libraries(pikmin2_audio PUBLIC pikmin2_headers starlet::os starlet::ai starlet::ar starlet::dsp
    starlet::dsp_recording)
target_compile_options(pikmin2_audio PRIVATE -ffunction-sections -fdata-sections)
