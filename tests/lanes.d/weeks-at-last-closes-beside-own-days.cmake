if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_at_last_closes_beside_own_days)
    pineforge_add_unit_test(test_weeks_at_last_closes_beside_own_days)
endif()
