if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_at_openings_with_an_early_one)
    pineforge_add_unit_test(test_days_at_openings_with_an_early_one)
endif()
