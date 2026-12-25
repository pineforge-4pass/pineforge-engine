if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_handed_in_with_the_stamps_of_days)
    pineforge_add_unit_test(test_weeks_handed_in_with_the_stamps_of_days)
endif()
