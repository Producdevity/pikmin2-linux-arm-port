# The console underneath the game. Starlet's SDK modules (Linux) provide the OS, disc,
# controllers, ARAM, audio interface, memory card, THP decoding and the GX hardware layer;
# the port keeps its memory setup, the C library differences and its GX state hooks.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()
find_package(Threads REQUIRED)
add_library(pikmin2_platform STATIC
    src/platform/memory.cpp
    src/platform/links.cpp
    src/platform/msl_runtime.cpp
    src/graphics/gx_port.cpp
    src/game/game_heap.cpp
    src/game/second_screen_publish.cpp
    src/platform/second_screen_status.cpp)
if(P2_DEV_TOOLS)
    target_sources(pikmin2_platform PRIVATE src/dev/dev_hooks.cpp)
    target_compile_definitions(pikmin2_platform PRIVATE P2_DEV_TOOLS=1)
endif()
target_include_directories(pikmin2_platform PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(pikmin2_platform PUBLIC pikmin2_headers starlet::os starlet::dvd starlet::pad starlet::ar
    starlet::card_sdk starlet::thp_sdk starlet::gx_fifo starlet::disc starlet::gx Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(pikmin2_platform PRIVATE -ffunction-sections -fdata-sections)

if(BUILD_TESTING)
    add_executable(pikmin2_big_endian_tests tests/compat/big_endian_tests.cpp)
    target_include_directories(pikmin2_big_endian_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/compat/include")
    target_link_libraries(pikmin2_big_endian_tests PRIVATE starlet::os)
    add_test(NAME pikmin2_big_endian COMMAND pikmin2_big_endian_tests)
endif()
