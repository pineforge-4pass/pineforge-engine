if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1474_close_waits_for_path_point)
    pineforge_add_unit_test(test_issue_1474_close_waits_for_path_point)
endif()
