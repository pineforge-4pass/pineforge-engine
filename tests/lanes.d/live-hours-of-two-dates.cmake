if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_hours_of_two_dates)
    pineforge_add_unit_test(test_live_hours_of_two_dates)
endif()
