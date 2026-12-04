if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1224_fixed_extreme_call_site)
    pineforge_add_unit_test(test_issue_1224_fixed_extreme_call_site)
endif()
