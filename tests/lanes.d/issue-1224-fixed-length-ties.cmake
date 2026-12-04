if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1224_fixed_length_ties)
    pineforge_add_unit_test(test_issue_1224_fixed_length_ties)
endif()
