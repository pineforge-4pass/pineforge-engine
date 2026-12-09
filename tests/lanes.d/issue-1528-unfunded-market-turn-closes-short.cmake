if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1528_unfunded_market_turn_closes_short)
    pineforge_add_unit_test(test_issue_1528_unfunded_market_turn_closes_short)
endif()
