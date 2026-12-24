if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weekend_dates_in_several_days)
    pineforge_add_unit_test(test_weekend_dates_in_several_days)
endif()
