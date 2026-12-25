if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_that_end_with_a_short_sunday)
    pineforge_add_unit_test(test_weeks_that_end_with_a_short_sunday)
endif()
