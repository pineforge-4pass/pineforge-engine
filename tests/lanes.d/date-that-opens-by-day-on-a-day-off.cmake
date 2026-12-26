if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_date_that_opens_by_day_on_a_day_off)
    pineforge_add_unit_test(test_date_that_opens_by_day_on_a_day_off)
endif()
