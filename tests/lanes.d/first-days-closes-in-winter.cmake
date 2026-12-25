if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_days_closes_in_winter)
    pineforge_add_unit_test(test_first_days_closes_in_winter)
endif()
