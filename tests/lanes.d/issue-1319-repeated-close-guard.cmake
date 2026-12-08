if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1319_repeated_close_guard)
    pineforge_add_unit_test(test_issue_1319_repeated_close_guard)
endif()
