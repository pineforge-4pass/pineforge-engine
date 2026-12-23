if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lower_array_by_calendar)
    pineforge_add_unit_test(test_lower_array_by_calendar)
endif()
