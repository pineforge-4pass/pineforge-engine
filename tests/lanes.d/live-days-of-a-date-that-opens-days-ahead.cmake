if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_days_of_a_date_that_opens_days_ahead)
    pineforge_add_unit_test(test_live_days_of_a_date_that_opens_days_ahead)
endif()
