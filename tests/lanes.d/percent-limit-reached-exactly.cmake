if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_percent_limit_reached_exactly)
    pineforge_add_unit_test(test_percent_limit_reached_exactly)
endif()
