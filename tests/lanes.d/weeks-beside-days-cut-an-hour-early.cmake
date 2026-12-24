if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_beside_days_cut_an_hour_early)
    pineforge_add_unit_test(test_weeks_beside_days_cut_an_hour_early)
endif()
