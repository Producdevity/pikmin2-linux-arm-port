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
add_library(pikmin2_setup STATIC "${p2_setup_dir}/prepare.cpp")
target_include_directories(pikmin2_setup PUBLIC "${p2_setup_root}/src")
target_compile_definitions(pikmin2_setup PRIVATE PIKMIN2_GPVE01_DOL_SHA1="${p2_setup_dol_sha1}")
target_link_libraries(pikmin2_setup PUBLIC starlet::disc)

add_executable(pikmin2-setup "${p2_setup_dir}/pikmin2_setup.cpp")
target_link_libraries(pikmin2-setup PRIVATE pikmin2_setup)

if(BUILD_TESTING)
    add_executable(pikmin2_setup_tests "${p2_setup_root}/tests/setup/setup_tests.cpp")
    target_compile_definitions(pikmin2_setup_tests PRIVATE PIKMIN2_GPVE01_DOL_SHA1="${p2_setup_dol_sha1}")
    target_link_libraries(pikmin2_setup_tests PRIVATE pikmin2_setup)
    add_test(NAME pikmin2_setup COMMAND pikmin2_setup_tests)
endif()
