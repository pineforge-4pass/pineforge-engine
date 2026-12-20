# The work counters are part of the debug library.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_prepared_calendar)
    pineforge_add_unit_test(test_prepared_calendar)
endif()
