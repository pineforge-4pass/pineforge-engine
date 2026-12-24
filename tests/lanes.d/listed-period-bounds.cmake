if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_period_bounds)
    pineforge_add_unit_test(test_listed_period_bounds)
endif()
