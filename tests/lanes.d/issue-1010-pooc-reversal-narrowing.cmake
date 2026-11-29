if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1010_pooc_close_reversal_narrowing)
    pineforge_add_unit_test(test_issue_1010_pooc_close_reversal_narrowing)
endif()
