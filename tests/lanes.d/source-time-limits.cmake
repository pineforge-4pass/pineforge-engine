if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_source_time_limits)
    pineforge_add_unit_test(test_source_time_limits)
endif()
