if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_periods_end_on_listed_days)
    pineforge_add_unit_test(test_periods_end_on_listed_days)
endif()
