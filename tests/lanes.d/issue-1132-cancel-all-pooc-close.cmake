if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1132_cancel_all_pooc_close)
    pineforge_add_unit_test(test_issue_1132_cancel_all_pooc_close)
endif()
