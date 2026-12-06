if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1372_short_close_split)
    pineforge_add_unit_test(test_issue_1372_short_close_split)
endif()
