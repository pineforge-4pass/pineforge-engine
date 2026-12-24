if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_supplied_rate_counts)
    pineforge_add_unit_test(test_supplied_rate_counts)
endif()
