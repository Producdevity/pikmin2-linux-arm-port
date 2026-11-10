# pikmin2-setup prepares gamedata/ from the user's disc image on the device.
get_filename_component(p2_setup_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# The supported main.dol is the one the pinned decomp builds byte-identically.
set(p2_setup_dol_sha1_file "${p2_setup_root}/third_party/pikmin2/config/GPVE01/build.sha1")
if(NOT EXISTS "${p2_setup_dol_sha1_file}")
    message(FATAL_ERROR "third_party/pikmin2 is missing; run git submodule update --init third_party/pikmin2")
endif()
file(STRINGS "${p2_setup_dol_sha1_file}" p2_setup_dol_line REGEX "  .*/main\\.dol$")
set(p2_setup_dol_sha1 "")
if(p2_setup_dol_line MATCHES "^([0-9a-f]+)  [^;]*$")
    set(p2_setup_dol_sha1 "${CMAKE_MATCH_1}")
endif()
string(LENGTH "${p2_setup_dol_sha1}" p2_setup_dol_sha1_length)
if(NOT p2_setup_dol_sha1_length EQUAL 40)
    message(FATAL_ERROR "${p2_setup_dol_sha1_file} does not name one main.dol SHA-1")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${p2_setup_dol_sha1_file}")

set(p2_setup_dir "${p2_setup_root}/src/setup")
add_library(pikmin2_setup STATIC
    "${p2_setup_dir}/sha1.cpp"
    "${p2_setup_dir}/disc.cpp"
    "${p2_setup_dir}/fst.cpp"
    "${p2_setup_dir}/prepare.cpp")
target_include_directories(pikmin2_setup PUBLIC "${p2_setup_root}/src")
target_compile_definitions(pikmin2_setup PRIVATE PIKMIN2_GPVE01_DOL_SHA1="${p2_setup_dol_sha1}")

# RVZ groups may be Zstandard frames. The pinned decoder is linked statically
# because some handheld firmware ships no libzstd.
set(p2_zstd "${p2_setup_root}/third_party/zstd/lib")
if(NOT EXISTS "${p2_zstd}/zstd.h")
    message(FATAL_ERROR "third_party/zstd is missing; run git submodule update --init third_party/zstd")
endif()
file(GLOB p2_zstd_decompress_sources "${p2_zstd}/common/*.c" "${p2_zstd}/decompress/*.c")
add_library(pikmin2_zstd_decompress STATIC ${p2_zstd_decompress_sources})
target_include_directories(pikmin2_zstd_decompress SYSTEM PUBLIC "${p2_zstd}")
target_compile_definitions(pikmin2_zstd_decompress PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0)
set_target_properties(pikmin2_zstd_decompress PROPERTIES C_STANDARD 99)

add_executable(pikmin2-setup
    "${p2_setup_dir}/pikmin2_setup.cpp"
    "${p2_setup_dir}/zstd_decompressor.cpp")
target_link_libraries(pikmin2-setup PRIVATE pikmin2_setup pikmin2_zstd_decompress)

if(BUILD_TESTING)
    # The tests build Zstandard-compressed images with the pinned encoder.
    file(GLOB p2_zstd_compress_sources "${p2_zstd}/compress/*.c")
    add_library(pikmin2_zstd_compress_tests STATIC ${p2_zstd_compress_sources})
    target_compile_definitions(pikmin2_zstd_compress_tests PRIVATE ZSTD_DISABLE_ASM=1)
    set_target_properties(pikmin2_zstd_compress_tests PROPERTIES C_STANDARD 99)
    target_link_libraries(pikmin2_zstd_compress_tests PUBLIC pikmin2_zstd_decompress)
    add_executable(pikmin2_setup_tests
        "${p2_setup_root}/tests/setup/setup_tests.cpp"
        "${p2_setup_dir}/zstd_decompressor.cpp")
    target_compile_definitions(pikmin2_setup_tests PRIVATE PIKMIN2_GPVE01_DOL_SHA1="${p2_setup_dol_sha1}")
    target_link_libraries(pikmin2_setup_tests PRIVATE pikmin2_setup pikmin2_zstd_compress_tests)
    add_test(NAME pikmin2_setup COMMAND pikmin2_setup_tests)
endif()
