if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reversal_percent_equity_full_size)
    pineforge_add_unit_test(test_reversal_percent_equity_full_size)
endif()
