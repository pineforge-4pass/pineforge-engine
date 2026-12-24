if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_week_behind_a_sundays_noon)
    pineforge_add_unit_test(test_first_week_behind_a_sundays_noon)
endif()
