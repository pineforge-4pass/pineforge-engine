if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1516_stop_fill_margin_bar)
    pineforge_add_unit_test(test_issue_1516_stop_fill_margin_bar)
endif()
