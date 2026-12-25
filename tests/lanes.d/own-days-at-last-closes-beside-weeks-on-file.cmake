if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_days_at_last_closes_beside_weeks_on_file)
    pineforge_add_unit_test(test_own_days_at_last_closes_beside_weeks_on_file)
endif()
