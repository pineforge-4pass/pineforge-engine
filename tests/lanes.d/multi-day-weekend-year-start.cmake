if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_multi_day_weekend_year_start)
    pineforge_add_unit_test(test_multi_day_weekend_year_start)
endif()
