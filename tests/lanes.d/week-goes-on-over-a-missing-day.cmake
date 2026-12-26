if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_goes_on_over_a_missing_day)
    pineforge_add_unit_test(test_week_goes_on_over_a_missing_day)
endif()
