if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_equity_share_limit)
    pineforge_add_unit_test(test_equity_share_limit)
endif()
