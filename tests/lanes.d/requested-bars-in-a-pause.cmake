# The work counters are part of the debug library.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_requested_bars_in_a_pause)
    pineforge_add_unit_test(test_requested_bars_in_a_pause)
endif()
