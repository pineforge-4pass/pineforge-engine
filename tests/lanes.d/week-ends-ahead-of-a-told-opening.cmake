if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_ends_ahead_of_a_told_opening)
    pineforge_add_unit_test(test_week_ends_ahead_of_a_told_opening)
endif()
