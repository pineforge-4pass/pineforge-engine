if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_by_other_dates_beside_a_list)
    pineforge_add_unit_test(test_weeks_by_other_dates_beside_a_list)
endif()
