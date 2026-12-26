# The work counters are part of the debug library. There the test reads them as well.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_day_asked_once)
    pineforge_add_unit_test(test_live_day_asked_once)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_definitions(test_live_day_asked_once PRIVATE COUNTS_LOOKS)
    endif()
endif()
