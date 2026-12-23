# The work counters are part of the debug library.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_native_events_written_once)
    pineforge_add_unit_test(test_native_events_written_once)
endif()
