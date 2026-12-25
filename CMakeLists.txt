cmake_minimum_required(VERSION 3.24)
project(Pikmin2LinuxArm VERSION 0.1.4 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(CTest)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
# Keep local build paths out of the released binaries.
add_compile_options("-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=")

option(P2_SANITIZE "Enable address and undefined-behavior sanitizers" OFF)
# Probe builds only: P2_DEV game-state actions (src/dev). The package script refuses such builds.
option(P2_DEV_TOOLS "Build the development state hooks" OFF)
set(P2_PROFILE_USE "" CACHE FILEPATH
  "Clang IR profile (.profdata) from an instrumented run of these sources, for profile-guided optimization")
if(P2_PROFILE_USE)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR NOT EXISTS "${P2_PROFILE_USE}")
    message(FATAL_ERROR "P2_PROFILE_USE needs Clang and an existing .profdata file")
  endif()
  # Code the profile never reached is optimized as before.
  add_compile_options("-fprofile-use=${P2_PROFILE_USE}" -Wno-profile-instr-unprofiled)
endif()
if(P2_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# The generated, patched decompilation. P2_DECOMP_DIR overrides it with a
# working tree during patch development.
set(P2_DECOMP_DIR "" CACHE PATH "Use this decompilation tree instead of preparing the pinned one")
if(P2_DECOMP_DIR)
  set(PIKMIN2_SOURCE_DIR "${P2_DECOMP_DIR}")
else()
  set(PIKMIN2_SOURCE_DIR "${CMAKE_BINARY_DIR}/pikmin2-decomp")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/prepare_pikmin2.py"
      --output "${PIKMIN2_SOURCE_DIR}"
    RESULT_VARIABLE prepare_result)
  if(NOT prepare_result EQUAL 0)
    message(FATAL_ERROR "Could not prepare the pinned Pikmin 2 source")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/third_party/pikmin2.lock.json"
    "${CMAKE_SOURCE_DIR}/tools/prepare_pikmin2.py"
    "${CMAKE_SOURCE_DIR}/patches/pikmin2/series")
  file(GLOB pikmin2_patches CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/patches/pikmin2/*.patch")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${pikmin2_patches})
endif()

foreach(module Setup Starlet Decomp Platform Card Audio Application)
  if(EXISTS "${CMAKE_SOURCE_DIR}/cmake/${module}.cmake")
    include("${CMAKE_SOURCE_DIR}/cmake/${module}.cmake")
  endif()
endforeach()

if(BUILD_TESTING)
  add_test(NAME upstream_workflow
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/upstream/test_prepare_pikmin2.py")
endif()
