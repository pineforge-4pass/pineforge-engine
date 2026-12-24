if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_weeks_beside_days_cut_early)
    pineforge_add_unit_test(test_own_weeks_beside_days_cut_early)
endif()
