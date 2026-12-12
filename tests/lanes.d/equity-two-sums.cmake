if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_equity_two_sums)
    pineforge_add_unit_test(test_equity_two_sums)
endif()
