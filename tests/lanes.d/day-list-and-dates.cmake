if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_list_and_dates)
    pineforge_add_unit_test(test_day_list_and_dates)
endif()
