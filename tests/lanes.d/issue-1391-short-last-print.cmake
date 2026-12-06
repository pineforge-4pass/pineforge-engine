if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1391_short_last_print)
    pineforge_add_unit_test(test_issue_1391_short_last_print)
endif()
