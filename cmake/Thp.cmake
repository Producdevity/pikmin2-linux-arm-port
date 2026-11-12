# The THP movie decoder test; thp.cpp itself is part of pikmin2_platform.
if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(pikmin2_thp_tests tests/platform/thp_tests.cpp src/platform/thp.cpp)
    target_include_directories(pikmin2_thp_tests PRIVATE "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(pikmin2_thp_tests PRIVATE pikmin2_headers starlet::os)
    add_test(NAME pikmin2_thp COMMAND pikmin2_thp_tests)
    set_tests_properties(pikmin2_thp PROPERTIES TIMEOUT 30)
endif()
