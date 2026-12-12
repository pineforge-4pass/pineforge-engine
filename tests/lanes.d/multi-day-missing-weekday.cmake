if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_multi_day_missing_weekday)
    pineforge_add_unit_test(test_multi_day_missing_weekday)
endif()
