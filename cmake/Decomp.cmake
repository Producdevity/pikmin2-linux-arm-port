# The game: the decompilation's own sources, compiled natively.
if(NOT EXISTS "${PIKMIN2_SOURCE_DIR}/include/types.h")
    message(FATAL_ERROR "No decompilation at ${PIKMIN2_SOURCE_DIR}")
endif()

add_library(pikmin2_headers INTERFACE)
target_include_directories(pikmin2_headers SYSTEM INTERFACE
    "${CMAKE_SOURCE_DIR}/src/compat/include"
    "${P2_STARLET_DIR}/include"
    "${PIKMIN2_SOURCE_DIR}/include/stl"
    "${PIKMIN2_SOURCE_DIR}/include")
target_compile_definitions(pikmin2_headers INTERFACE VERSION_GPVE01 PIKMIN2_NATIVE=1)
# MWCC's char is signed. Pointers stay below 4 GiB (src/platform/memory.hpp),
# so the game's pointer-to-u32 casts keep their value; -fms-extensions accepts them.
target_compile_options(pikmin2_headers INTERFACE
    -fsigned-char -fms-extensions -Wno-microsoft-cast
    "$<$<COMPILE_LANGUAGE:CXX>:-Wno-register>")

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/decomp_sources.py" "${PIKMIN2_SOURCE_DIR}"
    OUTPUT_VARIABLE pikmin2_objects OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE pikmin2_objects_result)
if(NOT pikmin2_objects_result EQUAL 0)
    message(FATAL_ERROR "Could not list the decompilation's sources")
endif()
string(REPLACE "\n" ";" pikmin2_objects "${pikmin2_objects}")
list(TRANSFORM pikmin2_objects PREPEND "${PIKMIN2_SOURCE_DIR}/")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PIKMIN2_SOURCE_DIR}/configure.py" "${CMAKE_SOURCE_DIR}/tools/decomp_sources.py")

add_library(pikmin2_game STATIC ${pikmin2_objects})
target_link_libraries(pikmin2_game PUBLIC pikmin2_headers)
set_target_properties(pikmin2_game PROPERTIES C_STANDARD 11 C_EXTENSIONS ON CXX_EXTENSIONS ON)
# Decompiled code is written for MWCC: its warnings are not actionable here.
# The decompiled code reinterprets memory through casts throughout (type punning MWCC allowed).
# MWCC returned whatever the return register held when a function ended without a
# return statement; clang treats that as unreachable. Trap there instead.
target_compile_options(pikmin2_game PRIVATE -w -fno-rtti -fno-exceptions -fno-strict-aliasing -ffunction-sections -fdata-sections
    "$<$<COMPILE_LANGUAGE:CXX>:-fcheck-new;-fsanitize=return;-fsanitize-trap=return>")

# Probe builds: the file select's story entry (patch to singleGS_FileSelect.cpp, src/dev/dev_hooks.cpp).
if(P2_DEV_TOOLS)
    set_source_files_properties("${PIKMIN2_SOURCE_DIR}/src/plugProjectKandoU/singleGS_FileSelect.cpp"
        PROPERTIES COMPILE_DEFINITIONS P2_DEV_TOOLS=1)
endif()

# MWCC built these C files as C++ (-lang=c++): they include C++ headers.
set(pikmin2_cxx_c_sources ${pikmin2_objects})
list(FILTER pikmin2_cxx_c_sources INCLUDE REGEX "/src/(sysGCU|JSystem/JAudio/dsp)/[^/]*\\.c$")
set_source_files_properties(${pikmin2_cxx_c_sources} PROPERTIES LANGUAGE CXX)
# The SDK's GX was built with -fp_contract off.
set(pikmin2_gx_sources ${pikmin2_objects})
list(FILTER pikmin2_gx_sources INCLUDE REGEX "/src/Dolphin/gx/")
set_source_files_properties(${pikmin2_gx_sources} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
