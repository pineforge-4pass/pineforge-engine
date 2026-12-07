if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1318_1319_close_call_sites)
    pineforge_add_unit_test(test_issue_1318_1319_close_call_sites)
endif()
