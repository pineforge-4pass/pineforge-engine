if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1222_pooc_same_bar_reversal)
    pineforge_add_unit_test(test_issue_1222_pooc_same_bar_reversal)
endif()
