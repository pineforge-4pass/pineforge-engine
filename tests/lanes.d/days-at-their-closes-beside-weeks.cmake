if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_at_their_closes_beside_weeks)
    pineforge_add_unit_test(test_days_at_their_closes_beside_weeks)
endif()
