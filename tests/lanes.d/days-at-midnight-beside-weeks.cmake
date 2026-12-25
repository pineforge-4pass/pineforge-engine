if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_at_midnight_beside_weeks)
    pineforge_add_unit_test(test_days_at_midnight_beside_weeks)
endif()
