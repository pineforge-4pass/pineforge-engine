if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_that_end_in_the_next_session)
    pineforge_add_unit_test(test_weeks_that_end_in_the_next_session)
endif()
