if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_quiet_days)
    pineforge_add_unit_test(test_quiet_days)
endif()

# The work counters are part of the debug library.
if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND TEST_SOURCES test_quiet_day_lookups)
    pineforge_add_unit_test(test_quiet_day_lookups)
endif()
