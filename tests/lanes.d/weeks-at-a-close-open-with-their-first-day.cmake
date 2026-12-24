if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_at_a_close_open_with_their_first_day)
    pineforge_add_unit_test(test_weeks_at_a_close_open_with_their_first_day)
endif()
