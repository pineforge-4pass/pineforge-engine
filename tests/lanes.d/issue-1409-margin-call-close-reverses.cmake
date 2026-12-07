if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1409_margin_call_close_reverses)
    pineforge_add_unit_test(test_issue_1409_margin_call_close_reverses)
endif()
