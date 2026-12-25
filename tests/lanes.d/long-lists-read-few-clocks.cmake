# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_long_lists_read_few_clocks)
    pineforge_add_unit_test(test_long_lists_read_few_clocks)
endif()
