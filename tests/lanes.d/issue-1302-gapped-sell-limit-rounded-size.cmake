if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1302_gapped_sell_limit_rounded_size)
    pineforge_add_unit_test(test_issue_1302_gapped_sell_limit_rounded_size)
endif()
