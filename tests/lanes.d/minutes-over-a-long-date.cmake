if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_minutes_over_a_long_date)
    pineforge_add_unit_test(test_minutes_over_a_long_date)
endif()
