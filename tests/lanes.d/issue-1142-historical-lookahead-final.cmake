if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1142_historical_lookahead_final)
    pineforge_add_unit_test(test_issue_1142_historical_lookahead_final)
endif()
