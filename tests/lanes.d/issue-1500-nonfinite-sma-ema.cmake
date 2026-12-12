if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1500_nonfinite_sma_ema)
    pineforge_add_unit_test(test_issue_1500_nonfinite_sma_ema)
endif()
