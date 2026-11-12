# The memory card test; card.cpp itself is part of pikmin2_platform.
if(BUILD_TESTING)
    add_executable(pikmin2_card_tests tests/platform/card_tests.cpp src/platform/card.cpp)
    target_include_directories(pikmin2_card_tests PRIVATE "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(pikmin2_card_tests PRIVATE pikmin2_guest_os starlet::card)
    add_test(NAME pikmin2_card COMMAND pikmin2_card_tests)
    set_tests_properties(pikmin2_card PROPERTIES TIMEOUT 60)
endif()
