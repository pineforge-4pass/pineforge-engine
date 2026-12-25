if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_hours_of_one_date_name_no_day_off)
    pineforge_add_unit_test(test_hours_of_one_date_name_no_day_off)
endif()
