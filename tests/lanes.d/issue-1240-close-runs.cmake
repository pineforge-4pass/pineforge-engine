if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1240_close_runs)
    pineforge_add_unit_test(test_issue_1240_close_runs)
endif()
