# The game executable needs the target's SDL2 and OpenGL ES 3.1 (Linux only).
if(NOT P2_GLES OR APPLE)
    return()
endif()
find_path(P2_SDL_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2 REQUIRED)
find_library(P2_SDL_LIBRARY SDL2 REQUIRED)
add_custom_target(pikmin2_version_source
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}" "-DVERSION=${PROJECT_VERSION}"
        "-DOUTPUT=${CMAKE_BINARY_DIR}/pikmin2_version.cpp" -P "${CMAKE_CURRENT_LIST_DIR}/WriteVersion.cmake"
    BYPRODUCTS "${CMAKE_BINARY_DIR}/pikmin2_version.cpp")
add_library(pikmin2_host_app STATIC src/application/host_app.cpp)
target_include_directories(pikmin2_host_app PRIVATE "${P2_SDL_INCLUDE_DIR}")
target_link_libraries(pikmin2_host_app PUBLIC pikmin2_platform pikmin2_audio starlet::gx_gles starlet::gx_fifo starlet::ai starlet::card_sdk starlet::dvd starlet::pad starlet::host "${P2_SDL_LIBRARY}" ${CMAKE_DL_LIBS})
if(P2_DEV_TOOLS)
    target_compile_definitions(pikmin2_host_app PRIVATE P2_DEV_TOOLS=1)
endif()
# The settings menu and performance overlay: present when its checkout exists, compiled out otherwise.
set(SPO_DIR "${CMAKE_SOURCE_DIR}/third_party/sbc-port-overlay" CACHE PATH "sbc-port-overlay checkout")
if(EXISTS "${SPO_DIR}/CMakeLists.txt")
    set(SPO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${SPO_DIR}" "${CMAKE_BINARY_DIR}/sbc-port-overlay" EXCLUDE_FROM_ALL)
    add_library(pikmin2_overlay_sdl STATIC "${SPO_DIR}/src/sdl2.c")
    target_include_directories(pikmin2_overlay_sdl PRIVATE "${P2_SDL_INCLUDE_DIR}")
    target_link_libraries(pikmin2_overlay_sdl PUBLIC spo_static)
    target_link_libraries(pikmin2_host_app PUBLIC pikmin2_overlay_sdl)
    target_compile_definitions(pikmin2_host_app PRIVATE PORT_HAS_OVERLAY=1)
    # The second screen's radar page (src/second_screen/second_screen.md).
    add_library(pikmin2_second_screen STATIC src/second_screen/assets.cpp src/second_screen/layout.cpp
        src/second_screen/view.cpp)
    target_include_directories(pikmin2_second_screen PUBLIC "${CMAKE_SOURCE_DIR}/src" PRIVATE "${STARLET_GLES_INCLUDE_DIR}")
    target_link_libraries(pikmin2_second_screen PUBLIC starlet::gx_gles)
    target_link_libraries(pikmin2_host_app PUBLIC pikmin2_second_screen)
endif()
add_executable(pikmin2 src/application/main.cpp "${CMAKE_BINARY_DIR}/pikmin2_version.cpp")
add_dependencies(pikmin2 pikmin2_version_source)
target_include_directories(pikmin2 PRIVATE "${P2_SDL_INCLUDE_DIR}")
target_link_libraries(pikmin2 PRIVATE pikmin2_host_app pikmin2_platform pikmin2_audio pikmin2_game starlet::gx_gles "${P2_SDL_LIBRARY}" ${CMAKE_DL_LIBS})
# Without PIE the executable's image sits low, which the low-memory model needs
# (src/platform/memory.hpp). Fatal-signal reports name the build ID.
target_link_options(pikmin2 PRIVATE -no-pie -Wl,--build-id=sha1 -Wl,--gc-sections)
set_target_properties(pikmin2 PROPERTIES POSITION_INDEPENDENT_CODE OFF)

# Development: draws a few frames through the game's own SDK GX emitters and the
# whole port path (FIFO, Starlet, display copy, VI), without the game.
add_executable(pikmin2_gx_smoke tests/graphics/gx_smoke.cpp "${CMAKE_BINARY_DIR}/pikmin2_version.cpp")
add_dependencies(pikmin2_gx_smoke pikmin2_version_source)
target_link_libraries(pikmin2_gx_smoke PRIVATE pikmin2_host_app pikmin2_platform pikmin2_audio pikmin2_game starlet::gx_gles)
target_link_options(pikmin2_gx_smoke PRIVATE -no-pie -Wl,--build-id=sha1 -Wl,--gc-sections)
