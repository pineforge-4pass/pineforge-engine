# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_rows_outside_hours_asked_once)
    pineforge_add_unit_test(test_rows_outside_hours_asked_once)
endif()
