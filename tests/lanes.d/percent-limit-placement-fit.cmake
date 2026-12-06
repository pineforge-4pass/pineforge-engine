if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_percent_limit_placement_fit)
    pineforge_add_unit_test(test_percent_limit_placement_fit)
endif()
