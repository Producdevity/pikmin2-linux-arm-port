# The console underneath the game: OS, disc, video, controllers, ARAM and the GX.
find_package(Threads REQUIRED)
add_library(pikmin2_platform STATIC
    src/platform/aram.cpp
    src/platform/card.cpp
    src/platform/crash_report.cpp
    src/platform/dvd.cpp
    src/platform/frame_trace.cpp
    src/platform/guest_cpu.cpp
    src/platform/host_allocation.cpp
    src/platform/low_memory.cpp
    src/platform/msl_runtime.cpp
    src/platform/os_core.cpp
    src/platform/os_misc.cpp
    src/platform/pad.cpp
    src/platform/thp.cpp
    src/platform/video.cpp
    src/graphics/gx_gpu.cpp
    src/graphics/gx_sdk.cpp
    src/game/game_heap.cpp)
if(P2_DEV_TOOLS)
    target_sources(pikmin2_platform PRIVATE src/dev/dev_hooks.cpp)
    target_compile_definitions(pikmin2_platform PRIVATE P2_DEV_TOOLS=1)
endif()
target_include_directories(pikmin2_platform PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(pikmin2_platform PUBLIC pikmin2_headers starlet::disc starlet::card starlet::gx Threads::Threads ${CMAKE_DL_LIBS})
if(TARGET starlet::gx_gles)
    target_link_libraries(pikmin2_platform PUBLIC starlet::gx_gles)
endif()
target_compile_options(pikmin2_platform PRIVATE -ffunction-sections -fdata-sections)

if(BUILD_TESTING)
    add_library(pikmin2_guest_os STATIC
        src/platform/guest_cpu.cpp src/platform/host_allocation.cpp src/platform/low_memory.cpp src/platform/os_core.cpp
        src/platform/crash_report.cpp)
    target_include_directories(pikmin2_guest_os PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(pikmin2_guest_os PUBLIC pikmin2_headers Threads::Threads ${CMAKE_DL_LIBS})
    add_executable(pikmin2_guest_cpu_tests tests/platform/guest_cpu_tests.cpp)
    target_link_libraries(pikmin2_guest_cpu_tests PRIVATE pikmin2_guest_os)
    add_test(NAME pikmin2_guest_cpu COMMAND pikmin2_guest_cpu_tests)
    set_tests_properties(pikmin2_guest_cpu PROPERTIES TIMEOUT 20)
    add_executable(pikmin2_dvd_tests tests/platform/dvd_tests.cpp src/platform/dvd.cpp)
    target_link_libraries(pikmin2_dvd_tests PRIVATE pikmin2_guest_os starlet::disc)
    add_test(NAME pikmin2_dvd COMMAND pikmin2_dvd_tests)
    set_tests_properties(pikmin2_dvd PROPERTIES TIMEOUT 20)
    add_executable(pikmin2_big_endian_tests tests/compat/big_endian_tests.cpp)
    target_include_directories(pikmin2_big_endian_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/compat/include")
    add_test(NAME pikmin2_big_endian COMMAND pikmin2_big_endian_tests)
endif()
